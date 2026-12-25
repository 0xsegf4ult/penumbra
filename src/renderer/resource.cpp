#include <renderer/resource.hpp>
#include <penumbra/types.hpp>
#include <penumbra/gpu.hpp>
#include <penumbra/config.hpp>
#include <penumbra/log.hpp>
#include <penumbra/panic.hpp>

#include <algorithm>
#include <cstring>
#include <format>
#include <utility>
#include <vector>

namespace penumbra
{

struct streambuffer_chunk
{
	constexpr static size_t size = 32 * 1024 * 1024;
	GPUPointer data;
	u64 syncval{0};
	u32 head{0u};
};

struct buffer_write_request
{
	GPUPointer src;
	GPUPointer dst;
	size_t size;
};

struct texture_write_request
{
	GPUPointer data;
	GPUTexture texture;
	u32 num_mips;
	u32 num_layers;
};

struct staging_chunk
{
	constexpr static size_t size = 4 * 1024 * 1024;
	GPUPointer data;
	u32 head{0u};
};

struct renderer_resource_state
{
	GPUSemaphore transfer_semaphore;
	u64 transfer_sync{0u};
	GPUCommandAllocator transfer_alloc{0u};

	std::vector<streambuffer_chunk> streambuffer;
	std::vector<buffer_write_request> bufwrites;
	std::vector<texture_write_request> texwrites;

	std::vector<staging_chunk> frame_staging[config::renderer_frames_in_flight];
	u32 staging_frame{0u};
	u32 staging_chunk{0u};

	GPUPointer geometry_vertex_pos;
	GPUPointer geometry_vertex_uv;
	GPUPointer geometry_vertex_nor_tan;
	GPUPointer geometry_skinned_vertex;
	GPUPointer geometry_index;
	GPUPointer geometry_cluster;
	GPUPointer geometry_lod;

	u32 geom_vertex_size{0u};
	u32 geom_skinned_vert_size{0u};
	u32 geom_index_size{0u};
	u32 geom_cluster_size{0u};
	u32 geom_lod_size{0u};

	u32 geom_vertex_capacity{10000000u};
	u32 geom_skinned_vert_capacity{100000u};
	u32 geom_index_capacity{50000000u};
        u32 geom_cluster_capacity{131072u};
	u32 geom_lod_capacity{65536u};

	GPUPointer material_buffer;
	u32 material_buffer_capacity{65536u};

	GPUPointer bone_buffer;
	std::vector<mat4> cpu_bones;
	bool bones_dirty{false};
	u32 bone_dirty_high{0u};
	u32 bone_size{0u};
	u32 bone_capacity{16384u};

	std::vector<std::pair<u32, u32>> free_vertex_ranges;
	std::vector<std::pair<u32, u32>> free_bone_ranges;
};

static renderer_resource_state* state = nullptr;

void renderer_resource_state_init()
{
	state = new renderer_resource_state();
	state->transfer_semaphore = gpu_create_semaphore(0);
	state->transfer_alloc = gpu_create_command_allocator(GPU_QUEUE_TRANSFER);

	state->streambuffer.push_back
	({
		gpu_allocate_memory(streambuffer_chunk::size, GPU_MEMORY_HOST, GPU_BUFFER_UPLOAD),
		0u, 0u
	});
	
	log::info("renderer: streambuffer size {} KB", state->streambuffer.size() * streambuffer_chunk::size / 1024);

	state->geometry_vertex_pos = gpu_allocate_memory(state->geom_vertex_capacity * sizeof(geom_position_format));
	state->geometry_vertex_uv = gpu_allocate_memory(state->geom_vertex_capacity * sizeof(geom_uv_format));
	state->geometry_vertex_nor_tan = gpu_allocate_memory(state->geom_vertex_capacity * sizeof(geom_nor_tan_format));
	
	state->geometry_skinned_vertex = gpu_allocate_memory(state->geom_skinned_vert_capacity * sizeof(geom_skinned_format));
	state->geometry_index = gpu_allocate_memory(state->geom_index_capacity * sizeof(geom_index_format), GPU_MEMORY_PRIVATE, GPU_BUFFER_INDEX);
	state->geometry_cluster = gpu_allocate_memory(state->geom_cluster_capacity * sizeof(geom_cluster_format));
	state->geometry_lod = gpu_allocate_memory(state->geom_lod_capacity * sizeof(geom_lod_format));

	state->material_buffer = gpu_allocate_memory(state->material_buffer_capacity * sizeof(render_material_data), GPU_MEMORY_MAPPED);
	renderer_write_material(0, render_material_data{});

	state->bone_buffer = gpu_allocate_memory(state->bone_capacity * sizeof(mat4));
	state->cpu_bones.resize(state->bone_capacity);
}

void renderer_resource_state_shutdown()
{
	for(auto& frame : state->frame_staging)
		for(auto& chunk : frame)
			gpu_free_memory(chunk.data);

	gpu_free_memory(state->bone_buffer);

	gpu_free_memory(state->material_buffer);

	gpu_free_memory(state->geometry_lod);
	gpu_free_memory(state->geometry_cluster);
	gpu_free_memory(state->geometry_index);
	gpu_free_memory(state->geometry_skinned_vertex);
	gpu_free_memory(state->geometry_vertex_nor_tan);
	gpu_free_memory(state->geometry_vertex_uv);
	gpu_free_memory(state->geometry_vertex_pos);

	for(auto& chunk : state->streambuffer)
		gpu_free_memory(chunk.data);

	gpu_destroy_command_allocator(state->transfer_alloc);
	gpu_destroy_semaphore(state->transfer_semaphore);
	delete state;
}

u64 renderer_resource_transfer_syncval()
{
	return state->transfer_sync;
}

void renderer_resource_copy_async()
{
	auto transfer_time = gpu_semaphore_read_counter(state->transfer_semaphore);
	for(auto& chunk : state->streambuffer)
	{
		if(chunk.syncval <= transfer_time)
			chunk.head = 0;
	}

	if(state->texwrites.empty() && state->bufwrites.empty())
		return;

	if(state->transfer_sync <= transfer_time)
		gpu_reset_command_allocator(state->transfer_alloc);

	auto cmd = gpu_record_commands(state->transfer_alloc);
	gpu_push_label(cmd, "uploads");

	for(auto& write : state->bufwrites)
		gpu_mem_copy(cmd, write.src, write.dst, write.size);

	state->bufwrites.clear();

	for(auto& write : state->texwrites)
	{
		gpu_texture_layout_transition(cmd, write.texture, GPU_STAGE_NONE, GPU_STAGE_TRANSFER, GPU_TEXTURE_LAYOUT_UNDEFINED, GPU_TEXTURE_LAYOUT_GENERAL);
		gpu_copy_to_texture(cmd, write.data, write.texture, write.num_mips, write.num_layers);
	}
	state->texwrites.clear();

	state->transfer_sync++;
	gpu_barrier(cmd, GPU_STAGE_TRANSFER, GPU_STAGE_ALL);
	gpu_emit_signal(cmd, GPU_STAGE_ALL, state->transfer_semaphore, state->transfer_sync);
	gpu_pop_label(cmd);
	gpu_submit(GPU_QUEUE_TRANSFER, cmd);
}

static streambuffer_chunk& stream_buffer_acquire(size_t size)
{
	if(size > streambuffer_chunk::size)
	{
		auto msg = std::format("stream_buffer_acquire: data size {} larger than chunk size {}", size, streambuffer_chunk::size);
		panic(msg.c_str());
	}

	for(auto& chunk: state->streambuffer)
	{
		if(chunk.head + size <= streambuffer_chunk::size)
			return chunk;
	}


	state->streambuffer.push_back
	({
		gpu_allocate_memory(streambuffer_chunk::size, GPU_MEMORY_HOST, GPU_BUFFER_UPLOAD),
		0u, 0u
	});

	log::info("renderer: streambuffer size {} KB", state->streambuffer.size() * streambuffer_chunk::size / 1024);

	return state->streambuffer.back();
}

void renderer_staging_begin_frame(u32 frame)
{
	for(auto& chunk : state->frame_staging[frame])
		chunk.head = 0;

	state->staging_frame = frame;
	state->staging_chunk = 0;
}

static staging_chunk& staging_acquire(size_t size)
{
	if(size > staging_chunk::size)
	{
		auto msg = std::format("staging_acquire: upload size {} larger than chunk size {}", size, staging_chunk::size);
		panic(msg.c_str());
	}

	auto& chunks = state->frame_staging[state->staging_frame];
	if(!chunks.empty() && state->staging_chunk < chunks.size() && chunks[state->staging_chunk].head + size <= staging_chunk::size)
		return chunks[state->staging_chunk];

	chunks.push_back
	({
		gpu_allocate_memory(staging_chunk::size, GPU_MEMORY_HOST, GPU_BUFFER_UPLOAD),
		0u
	});

	state->staging_chunk = static_cast<u32>(chunks.size()) - 1;
	return chunks.back();
}

bool renderer_staging_upload(GPUCommandBuffer cmd, GPUPointer dst, const void* src, size_t size)
{
	if(!size)
		return false;

	auto& chunk = staging_acquire(size);
	auto scratch = chunk.data + chunk.head;
	memcpy(gpu_map_memory(scratch), src, size);
	chunk.head += static_cast<u32>(size);

	gpu_mem_copy(cmd, scratch, dst, size);
	return true;
}

static u32 range_list_alloc(std::vector<std::pair<u32, u32>>& ranges, u32 count)
{
	for(auto it = ranges.begin(); it != ranges.end(); ++it)
	{
		if(it->second < count)
			continue;

		const u32 offset = it->first;
		it->first += count;
		it->second -= count;
		if(it->second == 0)
			ranges.erase(it);

		return offset;
	}

	return ~0u;
}

static void range_list_free(std::vector<std::pair<u32, u32>>& ranges, u32 offset, u32 count)
{
	if(count == 0)
		return;

	u32 end = offset + count;

	auto it = std::lower_bound(ranges.begin(), ranges.end(), offset,
		[](const std::pair<u32, u32>& range, u32 value) { return range.first < value; });

	while(it != ranges.end() && it->first <= end)
	{
		end = std::max(end, it->first + it->second);
		it = ranges.erase(it);
	}

	if(it != ranges.begin() && std::prev(it)->first + std::prev(it)->second >= offset)
	{
		auto prev = std::prev(it);
		end = std::max(end, prev->first + prev->second);
		offset = prev->first;
		it = ranges.erase(prev);
	}

	ranges.insert(it, {offset, end - offset});
}

u32 renderer_geometry_reserve_vertices(u32 count)
{
	const u32 recycled = range_list_alloc(state->free_vertex_ranges, count);
	if(recycled != ~0u)
		return recycled;

	auto offset = state->geom_vertex_size;
	if(offset + count > state->geom_vertex_capacity)
	{
		log::warn("renderer: out of vertex memory");
		return ~0u;
	}

	state->geom_vertex_size += count;
	return offset;
}

u32 renderer_geometry_write_vertices(const geom_position_format* pos_data, const geom_uv_format* uv_data, const geom_nor_tan_format* nrm_data, u32 count)
{
	auto offset = state->geom_vertex_size;
	if(offset + count >= state->geom_vertex_capacity)
	{
		log::warn("renderer: out of vertex memory!");
		return offset;
	}

	auto syncval = state->transfer_sync + 1;

	{
		auto size = count * sizeof(geom_position_format);
		auto& stream_block = stream_buffer_acquire(size);
		memcpy(gpu_map_memory(stream_block.data + stream_block.head), pos_data, size);
		state->bufwrites.push_back({stream_block.data + stream_block.head, state->geometry_vertex_pos + (offset * sizeof(geom_position_format)), size});
		stream_block.head += size;
		stream_block.syncval = syncval;
	}

	{
		auto size = count * sizeof(geom_uv_format);
		auto& stream_block = stream_buffer_acquire(size);
		memcpy(gpu_map_memory(stream_block.data + stream_block.head), uv_data, size);
		state->bufwrites.push_back({stream_block.data + stream_block.head, state->geometry_vertex_uv + (offset * sizeof(geom_uv_format)), size});
		stream_block.head += size;
		stream_block.syncval = syncval;
	}

	{
		auto size = count * sizeof(geom_nor_tan_format);
		auto& stream_block = stream_buffer_acquire(size);
		memcpy(gpu_map_memory(stream_block.data + stream_block.head), nrm_data, size);
		state->bufwrites.push_back({stream_block.data + stream_block.head, state->geometry_vertex_nor_tan + (offset * sizeof(geom_nor_tan_format)), size});
		stream_block.head += size;
		stream_block.syncval = syncval;
	}

	state->geom_vertex_size += count;
	return offset;
}

u32 renderer_geometry_write_skinned(const geom_skinned_format* data, u32 count)
{
	auto offset = state->geom_skinned_vert_size;
	if(offset + count >= state->geom_skinned_vert_capacity)
	{	
		log::warn("renderer: out of skinned vertex memory!");
		return offset;
	}

	auto size = count * sizeof(geom_skinned_format);
	auto& stream_block = stream_buffer_acquire(size);
	memcpy(gpu_map_memory(stream_block.data + stream_block.head), data, size);
	state->bufwrites.push_back({stream_block.data + stream_block.head, state->geometry_skinned_vertex + (offset * sizeof(geom_skinned_format)), size});
	stream_block.head += size;
	stream_block.syncval = state->transfer_sync + 1;
	state->geom_skinned_vert_size += count;
	return offset;
}

u32 renderer_geometry_write_indices(const geom_index_format* data, u32 count)
{
	auto offset = state->geom_index_size;
	if(offset + count >= state->geom_index_capacity)
	{
		log::warn("renderer: out of index memory!");
		return offset;
	}

	auto size = count * sizeof(geom_index_format);
	auto& stream_block = stream_buffer_acquire(size);
	memcpy(gpu_map_memory(stream_block.data + stream_block.head), data, size);
	state->bufwrites.push_back({stream_block.data + stream_block.head, state->geometry_index + (offset * sizeof(geom_index_format)), size});
	stream_block.head += size;
	stream_block.syncval = state->transfer_sync + 1;
	state->geom_index_size += count;
	return offset;
}

u32 renderer_geometry_write_clusters(const geom_cluster_format* data, u32 count)
{
	auto offset = state->geom_cluster_size;
	if(offset + count >= state->geom_cluster_capacity)
	{
		log::warn("renderer: out of cluster memory!");
		return offset;
	}

	auto size = count * sizeof(geom_cluster_format);
	auto& stream_block = stream_buffer_acquire(size);
	memcpy(gpu_map_memory(stream_block.data + stream_block.head), data, size);
	state->bufwrites.push_back({stream_block.data + stream_block.head, state->geometry_cluster + (offset * sizeof(geom_cluster_format)), size});
	stream_block.head += size;
	stream_block.syncval = state->transfer_sync + 1;
	state->geom_cluster_size += count;
	return offset;
}

u32 renderer_geometry_write_lods(const geom_lod_format* data, u32 count)
{
	auto offset = state->geom_lod_size;
	if(offset + count >= state->geom_lod_capacity)
	{
		log::warn("renderer: out of lod memory!");
		return offset;
	}

	auto size = count * sizeof(geom_lod_format);
	auto& stream_block = stream_buffer_acquire(size);
	memcpy(gpu_map_memory(stream_block.data + stream_block.head), data, size);
	state->bufwrites.push_back({stream_block.data + stream_block.head, state->geometry_lod + (offset * sizeof(geom_lod_format)), size});
	stream_block.head += size;
	stream_block.syncval = state->transfer_sync + 1;
	state->geom_lod_size += count;
	return offset;
}

renderer_geometry_storage renderer_geometry_get_storage()
{
	return
	{
		state->geometry_vertex_pos,
		state->geometry_vertex_uv,
		state->geometry_vertex_nor_tan,
		state->geometry_skinned_vertex,
		state->geometry_index,
		state->geometry_cluster,
		state->geometry_lod
	};
}

void renderer_write_texture(GPUTexture texture, std::span<const u8> data, u32 num_mips, u32 num_layers)
{
	auto& stream_block = stream_buffer_acquire(data.size());
	memcpy(gpu_map_memory(stream_block.data + stream_block.head), data.data(), data.size());
	state->texwrites.push_back({stream_block.data + stream_block.head, texture, num_mips, num_layers});
	stream_block.head += data.size();
	stream_block.syncval = state->transfer_sync + 1;
}

void renderer_write_material(u32 offset, const render_material_data& data)
{
	if(offset >= state->material_buffer_capacity)
	{
		log::warn("renderer_write_material: index [{}] out of range", offset);
		return;
	}

	memcpy(gpu_map_memory(state->material_buffer + offset * sizeof(render_material_data)), &data, sizeof(render_material_data));
}

void renderer_write_bones(u32 offset, const mat4* data, u16 count)
{
	if(static_cast<u64>(offset) + count > state->bone_capacity)
	{
		log::warn("renderer_write_bones: range [{}, {}) out of bone capacity [0, {})",
			offset, offset + count, state->bone_capacity);
		return;
	}

	memcpy(state->cpu_bones.data() + offset, data, sizeof(mat4) * count);
	state->bone_dirty_high = std::max(state->bone_dirty_high, offset + count);
	state->bones_dirty = true;
}

bool renderer_bones_flush(GPUCommandBuffer cmd)
{
	if(!state->bones_dirty)
		return false;

	const size_t bytes = state->bone_dirty_high * sizeof(mat4);
	const bool copied = renderer_staging_upload(cmd, state->bone_buffer, state->cpu_bones.data(), bytes);

	state->bones_dirty = false;
	state->bone_dirty_high = 0;
	return copied;
}

renderer_skinned_geometry_instance renderer_geometry_instantiate_skin(u32 vertex_offset, u32 vertex_count, u16 bone_count)
{
	constexpr u32 failure = ~0u;

	if(bone_count == 0)
	{
		log::error("renderer: cannot instantiate skinned geometry without bones");
		return {failure, 0u, 0u, 0u, 0u};
	}

	const u32 new_vtx_offset = renderer_geometry_reserve_vertices(vertex_count);
	if(new_vtx_offset == failure)
	{
		log::error("renderer: out of vertex memory for skinned instance");
		return {failure, 0u, 0u, 0u, 0u};
	}

	u32 bone_offset = range_list_alloc(state->free_bone_ranges, bone_count);
	if(bone_offset == failure)
	{
		if(state->bone_size + bone_count > state->bone_capacity)
		{
			log::error("renderer: out of bone memory!");
			range_list_free(state->free_vertex_ranges, new_vtx_offset, vertex_count);
			return {failure, 0u, 0u, 0u, 0u};
		}

		bone_offset = state->bone_size;
		state->bone_size += bone_count;
	}

	return {bone_offset, new_vtx_offset, vertex_offset, vertex_count, bone_count};
}

void renderer_geometry_release_skin(const renderer_skinned_geometry_instance& sg)
{
	range_list_free(state->free_bone_ranges, sg.bone_offset, sg.bone_count);
	range_list_free(state->free_vertex_ranges, sg.vertex_offset, sg.vertex_count);
}

GPUPointer renderer_material_get_storage()
{
	return state->material_buffer;
}

GPUPointer renderer_bones_get_storage()
{
	return state->bone_buffer;
}

}
