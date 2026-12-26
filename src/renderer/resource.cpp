#include <renderer/resource.hpp>
#include <penumbra/types.hpp>
#include <penumbra/gpu.hpp>
#include <penumbra/config.hpp>
#include <penumbra/log.hpp>
#include <penumbra/panic.hpp>
#include <penumbra/resource.hpp>
#include <penumbra/renderer.hpp>
#include <penumbra/renderer_geometry.hpp>
#include <penumbra/renderer_material.hpp>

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

static geometry_resource r_internal_geom_import(const geometry_import_desc& desc)
{
	bool is_skinned = desc.vertex_skinned != nullptr;	
	PENUMBRA_ASSERT((desc.vertex_pos && desc.vertex_uv && desc.vertex_nor_tan) || desc.vertex_skinned);
        PENUMBRA_ASSERT(desc.index);
        PENUMBRA_ASSERT(desc.cluster);
        PENUMBRA_ASSERT(desc.lod); 
        PENUMBRA_ASSERT(desc.vertex_count);
        PENUMBRA_ASSERT(desc.index_count);
        PENUMBRA_ASSERT(desc.cluster_count);
        PENUMBRA_ASSERT(desc.lod_count);
	 
	u32 voff;
        if(is_skinned)
        {
                voff = renderer_geometry_write_skinned(desc.vertex_skinned, desc.vertex_count);
        }
        else
        {
                voff = renderer_geometry_write_vertices
                (
                        desc.vertex_pos,
                        desc.vertex_uv,
                        desc.vertex_nor_tan,
                        desc.vertex_count
                );
        }

        u32 ioff = renderer_geometry_write_indices(desc.index, desc.index_count);
        u32 coff = renderer_geometry_write_clusters(desc.cluster, desc.cluster_count);
        u32 loff = renderer_geometry_write_lods(desc.lod, desc.lod_count);

	return
	{
		voff,
                desc.vertex_count,
                ioff,
                desc.index_count,
                coff,
                desc.cluster_count,
                desc.lod[0].cluster_count,
                loff,
                desc.lod_count,
                desc.sphere,
                renderer_resource_transfer_syncval() + 1,
                is_skinned
	};
}

static bool geometry_on_load(u32 index, const u8* hdr, size_t hdr_size, const u8* data, size_t data_size, u8* out_buffer)
{
	if(hdr_size < sizeof(geometry_resource_header))
		return false;

	auto* header = reinterpret_cast<const geometry_resource_header*>(hdr);

	bool is_skinned = (header->format == VERTEX_FORMAT_SKINNED);

	u32 vcount = 0;
	u32 icount = 0;
	u32 ccount = 0;

	const auto* lod_table = reinterpret_cast<const geom_lod_format*>(data + header->lod_offset);
	const auto* cluster_table = reinterpret_cast<const geom_cluster_format*>(data + header->cluster_offset);

	for(u32 l = 0; l < header->num_lods; l++)
	{
		ccount += lod_table[l].cluster_count;
		for(u32 i = 0; i < lod_table[l].cluster_count; i++)
		{
			u32 coff = i + lod_table[l].cluster_offset;
			vcount += cluster_table[coff].vertex_count;
			icount += cluster_table[coff].index_count;
		}
	}

	geometry_import_desc import_desc;
	import_desc.vertex_count = vcount;
	import_desc.index_count = icount;
	import_desc.cluster_count = ccount;
	import_desc.lod_count = header->num_lods;
	import_desc.sphere = header->sphere;
	
	if(is_skinned)
	{
		import_desc.vertex_skinned = reinterpret_cast<const geom_skinned_format*>(data + header->vpos_offset);
	}
	else
	{
		import_desc.vertex_pos = reinterpret_cast<const geom_position_format*>(data + header->vpos_offset);
		import_desc.vertex_uv = reinterpret_cast<const geom_uv_format*>(data + header->vuv_offset);
		import_desc.vertex_nor_tan = reinterpret_cast<const geom_nor_tan_format*>(data + header->vnorms_offset);
	}

	import_desc.index = reinterpret_cast<const geom_index_format*>(data + header->index_offset);
	import_desc.cluster = reinterpret_cast<const geom_cluster_format*>(data + header->cluster_offset);
	import_desc.lod = reinterpret_cast<const geom_lod_format*>(data + header->lod_offset);

	*(geometry_resource*)out_buffer = r_internal_geom_import(import_desc);	

	return true;
}

static bool texture_on_load(u32 index, const u8* hdr, size_t hdr_size, const u8* data, size_t data_size, u8* out_buffer)
{
	if(hdr_size < sizeof(texture_resource_header))
		return false;

	const auto* header = reinterpret_cast<const texture_resource_header*>(hdr);
	const auto* res_table = reinterpret_cast<const texture_subresource*>(data);
	
	u32 tex_size = 0u;
	u32 num_mips = 0u;
	u32 num_layers = 0u;
	for(u32 l = 0; l < header->num_subres; l++)
	{
		tex_size += res_table[l].data_size_bytes;
		num_mips = std::max(num_mips, res_table[l].level + 1);
		num_layers = std::max(num_layers, res_table[l].layer + 1);
	}

	GPUTexture tex = gpu_create_texture
	({
		.type = num_layers == 6 ? GPU_TEXTURE_CUBE : GPU_TEXTURE_2D,
		.dim = {res_table[0].width, res_table[0].height, 1u},
		.mip_count = num_mips,
		.layer_count = num_layers,
		.format = header->format,
		.usage = GPU_TEXTURE_SAMPLED
	});

	u32 data_offset = header->num_subres * sizeof(texture_subresource);
	renderer_write_texture(tex, {data + data_offset + res_table[0].data_offset, tex_size}, num_mips, num_layers);
	
	GPUTextureDescriptor descriptor = gpu_texture_view_descriptor(tex, {.type = num_layers == 6 ? GPU_TEXTURE_CUBE : GPU_TEXTURE_2D, .format = header->format});

	auto* res = reinterpret_cast<texture_resource*>(out_buffer);
	res->texture = tex;
	res->descriptor = descriptor;
	res->syncval = renderer_resource_transfer_syncval() + 1;

	return true;
}

static bool material_on_load(u32 index, const u8* hdr, size_t hdr_size, const u8* data, size_t data_size, u8* out_buffer)
{
	if(data_size < sizeof(material_file_format))
		return false;

	auto* mtl = reinterpret_cast<const material_file_format*>(data);

	material_resource tmp
	{
		.factors = mtl->factors,
		.flags = mtl->flags,
		.albedo = mtl->albedo ? resource_manager_load_by_id(mtl->albedo) : 0,
		.mro = mtl->mro ? resource_manager_load_by_id(mtl->mro) : 0,
		.normalmap = mtl->normalmap ? resource_manager_load_by_id(mtl->normalmap) : 0,
		.emissive = mtl->emissive ? resource_manager_load_by_id(mtl->emissive) : 0,
		.clearcoat = mtl->clearcoat
	};
	
	u32 albedo_handle = mtl->albedo ? ((texture_resource*)resource_manager_get(mtl->albedo, RESOURCE_TYPE_TEXTURE))->descriptor.handle : 0u;
	u32 mro_handle = mtl->mro ? ((texture_resource*)resource_manager_get(mtl->mro, RESOURCE_TYPE_TEXTURE))->descriptor.handle : 0u;
	u32 normalmap_handle = mtl->normalmap ? ((texture_resource*)resource_manager_get(mtl->normalmap, RESOURCE_TYPE_TEXTURE))->descriptor.handle : 0u;
	u32 emissive_handle = mtl->emissive ? ((texture_resource*)resource_manager_get(mtl->emissive, RESOURCE_TYPE_TEXTURE))->descriptor.handle : 0u;

	*(material_resource*)out_buffer = tmp;
	renderer_write_material(index, 
	{
		.factors = mtl->factors,
		.flags = mtl->flags,
		.albedo = albedo_handle,
		.mro = mro_handle,
		.normalmap = normalmap_handle,
		.emissive = emissive_handle,
		.clearcoat = mtl->clearcoat
	});

	return true;
}

static void texture_on_unload(u32 index, u8* data)
{
	auto* res = reinterpret_cast<texture_resource*>(data);
	gpu_destroy_texture(res->texture);
	gpu_free_descriptor(res->descriptor);
}

static void material_on_unload(u32 index, u8* data)
{
	auto* res = reinterpret_cast<material_resource*>(data);
	resource_manager_unload(res->albedo);
	resource_manager_unload(res->mro);
	resource_manager_unload(res->normalmap);
	resource_manager_unload(res->emissive);
}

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

	resource_manager_register_pool(RESOURCE_TYPE_GEOMETRY, sizeof(geometry_resource), 65536, geometry_on_load, nullptr);
	resource_manager_register_pool(RESOURCE_TYPE_TEXTURE, sizeof(texture_resource), 65536, texture_on_load, texture_on_unload);
	resource_manager_register_pool(RESOURCE_TYPE_MATERIAL, sizeof(material_resource), 65536, material_on_load, material_on_unload);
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

ResourceID renderer_create_runtime_geometry(const geometry_import_desc& desc)
{	
	geometry_resource tmp = r_internal_geom_import(desc);
	return resource_manager_create(RESOURCE_TYPE_GEOMETRY, (const u8*)&tmp);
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
