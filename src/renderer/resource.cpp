#include <renderer/resource.h>
#include <penumbra/base.h>
#include <penumbra/gpu.h>
#include <penumbra/config.h>
#include <penumbra/log.h>
#include <penumbra/resource.h>
#include <penumbra/renderer.h>
#include <penumbra/renderer_geometry.h>
#include <penumbra/renderer_material.h>
#include <penumbra/resource_format.h>
#include <penumbra/format/geometry.h>
#include <penumbra/format/material.h>
#include <penumbra/format/texture.h>

namespace penumbra {

struct streambuffer_chunk {
	constexpr static usize size = 32 * 1024 * 1024;
	GPUPointer data;
	u64 syncval{0};
	u32 head{0u};
};

struct buffer_write_request {
	GPUPointer src;
	GPUPointer dst;
	usize size;
};

struct texture_write_request {
	GPUPointer data;
	GPUTexture texture;
	u32 num_mips;
	u32 num_layers;
};

struct staging_chunk {
	constexpr static usize size = 4 * 1024 * 1024;
	GPUPointer data;
	u32 head;
};

struct resource_range {
	u32 base;
	u32 len;
};

struct renderer_resource_state {
	GPUSemaphore transfer_semaphore;
	u64 transfer_sync{0u};
	GPUCommandAllocator transfer_alloc{0u};

	Array<streambuffer_chunk> streambuffer;
	Array<buffer_write_request> bufwrites;
	Array<texture_write_request> texwrites;

	Array<staging_chunk> frame_staging[config::renderer_frames_in_flight];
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
	Array<Mat4f> cpu_bones;
	bool bones_dirty{false};
	u32 bone_dirty_high{0u};
	u32 bone_size{0u};
	u32 bone_capacity{16384u};

	Array<resource_range> free_vertex_ranges;
	Array<resource_range> free_bone_ranges;
};

static renderer_resource_state* state = nullptr;

static bool section_matches_count(Slice<const u8> bytes, u32 count, usize element_size)
{
	const u64 expected = static_cast<u64>(count) * element_size;
	return expected == bytes.len;
}

format::texture_format texture_format_from_gpu(GPUFormat gpu_format)
{
	switch(gpu_format) {
	case GPU_FORMAT_R8_UNORM:		return format::texture_format::r8_unorm;
	case GPU_FORMAT_RG8_UNORM:		return format::texture_format::rg8_unorm;
	case GPU_FORMAT_RGBA8_UNORM:		return format::texture_format::rgba8_unorm;
	case GPU_FORMAT_RGBA8_SRGB:		return format::texture_format::rgba8_srgb;
	case GPU_FORMAT_BGRA8_SRGB:		return format::texture_format::bgra8_srgb;
	case GPU_FORMAT_RG16_SFLOAT:		return format::texture_format::rg16_sfloat;
	case GPU_FORMAT_D16_UNORM:		return format::texture_format::d16_unorm;
	case GPU_FORMAT_D32_SFLOAT:		return format::texture_format::d32_sfloat;
	case GPU_FORMAT_R32_UINT:		return format::texture_format::r32_uint;
	case GPU_FORMAT_B10GR11_UFLOAT:		return format::texture_format::b10gr11_ufloat;
	case GPU_FORMAT_RGBA16_SFLOAT:		return format::texture_format::rgba16_sfloat;
	case GPU_FORMAT_RGB10A2_UNORM:		return format::texture_format::rgb10a2_unorm;
	case GPU_FORMAT_BC4_UNORM:		return format::texture_format::bc4_unorm;
	case GPU_FORMAT_BC5_UNORM:		return format::texture_format::bc5_unorm;
	case GPU_FORMAT_BC6H_UFLOAT:		return format::texture_format::bc6h_ufloat;
	case GPU_FORMAT_BC7_UNORM:		return format::texture_format::bc7_unorm;
	case GPU_FORMAT_BC7_SRGB:		return format::texture_format::bc7_srgb;
	default:				return format::texture_format::undefined;
	}
}

GPUFormat gpu_format_from_texture_format(format::texture_format tex_format)
{
	switch(tex_format) {
	case format::texture_format::r8_unorm:		return GPU_FORMAT_R8_UNORM;
	case format::texture_format::rg8_unorm:		return GPU_FORMAT_RG8_UNORM;
	case format::texture_format::rgba8_unorm:	return GPU_FORMAT_RGBA8_UNORM;
	case format::texture_format::rgba8_srgb:	return GPU_FORMAT_RGBA8_SRGB;
	case format::texture_format::bgra8_srgb:	return GPU_FORMAT_BGRA8_SRGB;
	case format::texture_format::rg16_sfloat:	return GPU_FORMAT_RG16_SFLOAT;
	case format::texture_format::d16_unorm:		return GPU_FORMAT_D16_UNORM;
	case format::texture_format::d32_sfloat:	return GPU_FORMAT_D32_SFLOAT;
	case format::texture_format::r32_uint:		return GPU_FORMAT_R32_UINT;
	case format::texture_format::b10gr11_ufloat:	return GPU_FORMAT_B10GR11_UFLOAT;
	case format::texture_format::rgba16_sfloat:	return GPU_FORMAT_RGBA16_SFLOAT;
	case format::texture_format::rgb10a2_unorm:	return GPU_FORMAT_RGB10A2_UNORM;
	case format::texture_format::bc4_unorm:		return GPU_FORMAT_BC4_UNORM;
	case format::texture_format::bc5_unorm:		return GPU_FORMAT_BC5_UNORM;
	case format::texture_format::bc6h_ufloat:	return GPU_FORMAT_BC6H_UFLOAT;
	case format::texture_format::bc7_unorm:		return GPU_FORMAT_BC7_UNORM;
	case format::texture_format::bc7_srgb:		return GPU_FORMAT_BC7_SRGB;
	default:					return GPU_FORMAT_UNDEFINED;
	}
}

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
        if(is_skinned) {
                voff = renderer_geometry_write_skinned(desc.vertex_skinned, desc.vertex_count);
        }  else {
                voff = renderer_geometry_write_vertices(
                        desc.vertex_pos,
                        desc.vertex_uv,
                        desc.vertex_nor_tan,
                        desc.vertex_count
                );
        }

        u32 ioff = renderer_geometry_write_indices(desc.index, desc.index_count);
        u32 coff = renderer_geometry_write_clusters(desc.cluster, desc.cluster_count);
        u32 loff = renderer_geometry_write_lods(desc.lod, desc.lod_count);

	u32 l0_cluster_count = desc.l0_cluster_count;
	if(!l0_cluster_count && desc.lod && desc.lod_count)
		l0_cluster_count = desc.lod[0].cluster_count;

	return {
		voff,
                desc.vertex_count,
                ioff,
                desc.index_count,
                coff,
                desc.cluster_count,
                l0_cluster_count,
                loff,
                desc.lod_count,
                desc.sphere,
                renderer_resource_transfer_syncval() + 1,
                is_skinned
	};
}

static bool geometry_on_load(u32 index, const format::resource_view& view, Slice<const ResourceID> dependencies, Slice<u8> out_buffer)
{
	(void)index;
	if(dependencies.len)
		return false;

	format::geometry_meta meta{};
	if(!format::read_section_object(view, format::RESOURCE_SECTION_GEOMETRY_META, meta))
		return false;

	const bool is_skinned = meta.vertex_format == static_cast<u32>(format::geometry_vertex_format::skinned);
	if(!is_skinned && meta.vertex_format != static_cast<u32>(format::geometry_vertex_format::static_mesh))
		return false;

	if(meta.index_width != sizeof(geom_index_format))
		return false;

	if(meta.vertex_count == 0 || meta.index_count == 0 || meta.cluster_count == 0 || meta.lod_count == 0)
		return false;

	if(meta.l0_cluster_count == 0 || meta.l0_cluster_count > meta.cluster_count)
		return false;

	const auto index_section = view.section(format::RESOURCE_SECTION_GEOMETRY_INDEX);
	const auto cluster_section = view.section(format::RESOURCE_SECTION_GEOMETRY_CLUSTER);
	const auto lod_section = view.section(format::RESOURCE_SECTION_GEOMETRY_LOD);

	if(!section_matches_count(index_section, meta.index_count, sizeof(geom_index_format)) ||
		!section_matches_count(cluster_section, meta.cluster_count, sizeof(geom_cluster_format)) ||
		!section_matches_count(lod_section, meta.lod_count, sizeof(geom_lod_format)))
		return false;

	geometry_import_desc desc{};
	desc.vertex_count = meta.vertex_count;
	desc.index_count = meta.index_count;
	desc.cluster_count = meta.cluster_count;
	desc.lod_count = meta.lod_count;
	desc.l0_cluster_count = meta.l0_cluster_count;
	desc.sphere = {meta.sphere[0], meta.sphere[1], meta.sphere[2], meta.sphere[3]};

	if(is_skinned) {
		const auto skinned_section = view.section(format::RESOURCE_SECTION_GEOMETRY_VERTEX_SKINNED);
		if(!section_matches_count(skinned_section, meta.vertex_count, sizeof(geom_skinned_format)))
			return false;

		if(view.section(format::RESOURCE_SECTION_GEOMETRY_VERTEX_POS).len ||
			view.section(format::RESOURCE_SECTION_GEOMETRY_VERTEX_UV).len ||
			view.section(format::RESOURCE_SECTION_GEOMETRY_VERTEX_NOR_TAN).len)
			return false;

		desc.vertex_skinned = reinterpret_cast<const geom_skinned_format*>(skinned_section.data);
	} else {
		if(view.section(format::RESOURCE_SECTION_GEOMETRY_VERTEX_SKINNED).len)
			return false;

		const auto pos_section = view.section(format::RESOURCE_SECTION_GEOMETRY_VERTEX_POS);
		const auto uv_section = view.section(format::RESOURCE_SECTION_GEOMETRY_VERTEX_UV);
		const auto nor_section = view.section(format::RESOURCE_SECTION_GEOMETRY_VERTEX_NOR_TAN);

		if(!section_matches_count(pos_section, meta.vertex_count, sizeof(geom_position_format)) ||
			!section_matches_count(uv_section, meta.vertex_count, sizeof(geom_uv_format)) ||
			!section_matches_count(nor_section, meta.vertex_count, sizeof(geom_nor_tan_format)))
			return false;

		desc.vertex_pos = reinterpret_cast<const geom_position_format*>(pos_section.data);
		desc.vertex_uv = reinterpret_cast<const geom_uv_format*>(uv_section.data);
		desc.vertex_nor_tan = reinterpret_cast<const geom_nor_tan_format*>(nor_section.data);
	}

	desc.index = reinterpret_cast<const geom_index_format*>(index_section.data);
	desc.cluster = reinterpret_cast<const geom_cluster_format*>(cluster_section.data);
	desc.lod = reinterpret_cast<const geom_lod_format*>(lod_section.data);

	PENUMBRA_ASSERT(out_buffer.len >= sizeof(geometry_resource));
	*(geometry_resource*)out_buffer.data = r_internal_geom_import(desc);

	return true;
}

static bool texture_on_load(u32 index, const format::resource_view& view, Slice<const ResourceID> dependencies, Slice<u8> out_buffer)
{
	(void)index;
	if(dependencies.len)
		return false;

	format::texture_meta meta{};
	if(!format::read_section_object(view, format::RESOURCE_SECTION_TEXTURE_META, meta))
		return false;

	const auto dimension = static_cast<format::texture_dimension>(meta.dimension);
	const auto texture_format = static_cast<format::texture_format>(meta.format);
	if(meta.format == 0 || meta.format >= static_cast<u32>(format::texture_format::count))
		return false;

	if(format::texture_format_size(texture_format, 1u, 1u, 1u) == 0)
		return false;

	if(meta.width == 0 || meta.height == 0 || meta.mip_count == 0 || meta.layer_count == 0)
		return false;

	if(meta.mip_count > 32)
		return false;

	GPUTextureType gpu_type{GPU_TEXTURE_2D};
	u32 gpu_layers = 1u;
	u32 expected_subresources = 0u;

	switch(dimension) {
	case format::texture_dimension::d2:
		if(meta.layer_count != 1 || meta.depth != 1)
			return false;
		gpu_type = GPU_TEXTURE_2D;
		gpu_layers = 1u;
		expected_subresources = meta.mip_count;
		break;
	case format::texture_dimension::d2_array:
		if(meta.depth != 1)
			return false;
		gpu_type = GPU_TEXTURE_2D_ARRAY;
		gpu_layers = meta.layer_count;
		expected_subresources = meta.mip_count * meta.layer_count;
		break;
	case format::texture_dimension::d3:
		if(meta.layer_count != 1 || meta.depth == 0)
			return false;
		gpu_type = GPU_TEXTURE_3D;
		gpu_layers = 1u;
		expected_subresources = meta.mip_count;
		break;
	case format::texture_dimension::cube:
		if(meta.depth != 1 || meta.layer_count < 6 || meta.layer_count % 6 != 0)
			return false;
		gpu_type = GPU_TEXTURE_CUBE;
		gpu_layers = meta.layer_count;
		expected_subresources = meta.mip_count * meta.layer_count;
		break;
	default:
		return false;
	}

	if(meta.subresource_count != expected_subresources)
		return false;

	const auto subresource_section = view.section(format::RESOURCE_SECTION_TEXTURE_SUBRESOURCES);
	const auto data_section = view.section(format::RESOURCE_SECTION_TEXTURE_DATA);
	if(!section_matches_count(subresource_section, meta.subresource_count, sizeof(format::texture_subresource)))
		return false;
	if(!data_section.len)
		return false;

	u64 expected_offset = 0;
	for(u32 i = 0; i < meta.subresource_count; i++) {
		format::texture_subresource entry{};
		memcpy(&entry, subresource_section.data + static_cast<usize>(i) * sizeof(entry), sizeof(entry));

		const u32 expected_mip = (dimension == format::texture_dimension::d3) ? i : (i / meta.layer_count);
		const u32 expected_layer = (dimension == format::texture_dimension::d3) ? 0u : (i % meta.layer_count);

		const u32 expected_width = u32_max(1u, meta.width >> expected_mip);
		const u32 expected_height = u32_max(1u, meta.height >> expected_mip);
		const u32 expected_depth = (dimension == format::texture_dimension::d3)
			? u32_max(1u, meta.depth >> expected_mip)
			: 1u;

		if(entry.mip != expected_mip || entry.layer != expected_layer || entry.reserved != 0u)
			return false;
		if(entry.width != expected_width || entry.height != expected_height || entry.depth != expected_depth)
			return false;

		const u64 expected_size = format::texture_format_size(texture_format, expected_width, expected_height, expected_depth);
		if(!expected_size || entry.size != expected_size || entry.offset != expected_offset)
			return false;

		if(expected_offset > UINT64_MAX - entry.size)
			return false;
		expected_offset += entry.size;
	}

	if(expected_offset != data_section.len)
		return false;

	GPUTexture tex = gpu_create_texture({
		.type = gpu_type,
		.dim = {meta.width, meta.height, dimension == format::texture_dimension::d3 ? meta.depth : 1u},
		.mip_count = meta.mip_count,
		.layer_count = gpu_layers,
		.format = gpu_format_from_texture_format(texture_format),
		.usage = GPU_TEXTURE_SAMPLED
	});

	renderer_write_texture(tex, data_section, meta.mip_count, gpu_layers);

	GPUTextureDescriptor descriptor = gpu_texture_view_descriptor(tex, {.type = gpu_type, .format = gpu_format_from_texture_format(texture_format)});

	PENUMBRA_ASSERT(out_buffer.len >= sizeof(texture_resource));

	auto* res = reinterpret_cast<texture_resource*>(out_buffer.data);
	res->texture = tex;
	res->descriptor = descriptor;
	res->syncval = renderer_resource_transfer_syncval() + 1;

	return true;
}

static bool material_on_load(u32 index, const format::resource_view& view, Slice<const ResourceID> dependencies, Slice<u8> out_buffer)
{
	format::material_meta meta{};
	if(!format::read_section_object(view, format::RESOURCE_SECTION_MATERIAL_META, meta))
		return false;

	constexpr u32 known_flags =
		MATERIAL_ALPHA_MASK |
		MATERIAL_ALPHA_BLEND |
		MATERIAL_DOUBLE_SIDED |
		MATERIAL_CLEARCOAT |
		MATERIAL_ANISOTROPIC;
	if(meta.flags & ~known_flags)
		return false;

	auto dependency_slot = [&](u32 dep_index) -> ResourceID
	{
		if(dep_index == format::invalid_dependency)
			return ResourceID{};
		if(dep_index >= dependencies.len)
			return ResourceID{};
		return dependencies[dep_index];
	};

	auto valid_dependency = [&](u32 dep_index)
	{
		return dep_index == format::invalid_dependency || dep_index < dependencies.len;
	};

	if(!valid_dependency(meta.albedo_dep) ||
		!valid_dependency(meta.mro_dep) ||
		!valid_dependency(meta.normalmap_dep) ||
		!valid_dependency(meta.emissive_dep))
		return false;

	if(dependencies.len > 4)
		return false;

	bool referenced[4] = {};
	const u32 dependency_slots[4] = {meta.albedo_dep, meta.mro_dep, meta.normalmap_dep, meta.emissive_dep};
	for(u32 slot : dependency_slots) {
		if(slot == format::invalid_dependency)
			continue;
		referenced[slot] = true;
	}

	for(u32 i = 0; i < dependencies.len; i++) {
		if(!referenced[i])
			return false;
	}

	material_resource tmp{};
	tmp.factors.albedo = {meta.albedo[0], meta.albedo[1], meta.albedo[2], meta.albedo[3]};
	tmp.factors.roughness = meta.roughness;
	tmp.factors.metallic = meta.metallic;
	tmp.factors.normal = meta.normal;
	tmp.factors.reflectivity = meta.reflectivity;
	tmp.factors.alpha_cf = meta.alpha_cf;
	tmp.factors.emissive = {meta.emissive[0], meta.emissive[1], meta.emissive[2]};
	tmp.flags = meta.flags;
	tmp.albedo = dependency_slot(meta.albedo_dep);
	tmp.mro = dependency_slot(meta.mro_dep);
	tmp.normalmap = dependency_slot(meta.normalmap_dep);
	tmp.emissive = dependency_slot(meta.emissive_dep);
	tmp.clearcoat.factor = meta.clearcoat_factor;
	tmp.clearcoat.roughness_factor = meta.clearcoat_roughness_factor;

	auto texture_handle = [](ResourceID rid) -> u32
	{
		if(!rid)
			return 0u;

		auto* tex = reinterpret_cast<texture_resource*>(resource_manager_get(rid, RESOURCE_TYPE_TEXTURE));
		return tex ? tex->descriptor.handle : 0u;
	};

	const u32 albedo_handle = texture_handle(tmp.albedo);
	const u32 mro_handle = texture_handle(tmp.mro);
	const u32 normalmap_handle = texture_handle(tmp.normalmap);
	const u32 emissive_handle = texture_handle(tmp.emissive);

	if((tmp.albedo && !albedo_handle) ||
		(tmp.mro && !mro_handle) ||
		(tmp.normalmap && !normalmap_handle) ||
		(tmp.emissive && !emissive_handle))
		return false;

	PENUMBRA_ASSERT(out_buffer.len >= sizeof(material_resource));

	*(material_resource*)out_buffer.data = tmp;
	renderer_write_material(index, 
	{
		.factors = tmp.factors,
		.flags = tmp.flags,
		.albedo = albedo_handle,
		.mro = mro_handle,
		.normalmap = normalmap_handle,
		.emissive = emissive_handle,
		.clearcoat = tmp.clearcoat
	});

	return true;
}

static void texture_on_unload(u32 index, Slice<u8> data)
{
	PENUMBRA_ASSERT(data.len >= sizeof(texture_resource));
	auto* res = reinterpret_cast<texture_resource*>(data.data);
	gpu_destroy_texture(res->texture);
	gpu_free_descriptor(res->descriptor);
}

static void material_on_unload(u32 index, Slice<u8> data)
{
	PENUMBRA_ASSERT(data.len >= sizeof(material_resource));
	auto* res = reinterpret_cast<material_resource*>(data.data);
	resource_manager_unload(res->albedo);
	resource_manager_unload(res->mro);
	resource_manager_unload(res->normalmap);
	resource_manager_unload(res->emissive);
}

void renderer_resource_state_init(Arena* arena)
{
	state = arena_push<renderer_resource_state>(arena);
	state->geom_vertex_capacity = 10000000u;
	state->geom_skinned_vert_capacity = 100000u;
	state->geom_index_capacity = 50000000u;
	state->geom_cluster_capacity = 131072u;
	state->geom_lod_capacity = 65536u;
	state->material_buffer_capacity = 65536u;
	state->bone_capacity = 16384u;

	state->transfer_semaphore = gpu_create_semaphore(0);
	state->transfer_alloc = gpu_create_command_allocator(GPU_QUEUE_TRANSFER);
	state->cpu_bones = array_init<Mat4f>(arena, state->bone_capacity);
	state->streambuffer = array_init<streambuffer_chunk>(arena, 64);
	array_push(&state->streambuffer, {
		gpu_allocate_memory(streambuffer_chunk::size, GPU_MEMORY_HOST, GPU_BUFFER_UPLOAD),
		0u, 0u
	});

	state->bufwrites = array_init<buffer_write_request>(arena, 64);
	state->texwrites = array_init<texture_write_request>(arena, 256);

	for(int i = 0; i < config::renderer_frames_in_flight; i++)
		state->frame_staging[i] = array_init<staging_chunk>(arena, 16);

	state->free_vertex_ranges = array_init<resource_range>(arena, 1024);
	state->free_bone_ranges = array_init<resource_range>(arena, 128);
	
	log_info("renderer: streambuffer size %zu KB", state->streambuffer.len * streambuffer_chunk::size / 1024);

	state->geometry_vertex_pos = gpu_allocate_memory(state->geom_vertex_capacity * sizeof(geom_position_format));
	state->geometry_vertex_uv = gpu_allocate_memory(state->geom_vertex_capacity * sizeof(geom_uv_format));
	state->geometry_vertex_nor_tan = gpu_allocate_memory(state->geom_vertex_capacity * sizeof(geom_nor_tan_format));
	
	state->geometry_skinned_vertex = gpu_allocate_memory(state->geom_skinned_vert_capacity * sizeof(geom_skinned_format));
	state->geometry_index = gpu_allocate_memory(state->geom_index_capacity * sizeof(geom_index_format), GPU_MEMORY_PRIVATE, GPU_BUFFER_INDEX);
	state->geometry_cluster = gpu_allocate_memory(state->geom_cluster_capacity * sizeof(geom_cluster_format));
	state->geometry_lod = gpu_allocate_memory(state->geom_lod_capacity * sizeof(geom_lod_format));

	state->material_buffer = gpu_allocate_memory(state->material_buffer_capacity * sizeof(render_material_data), GPU_MEMORY_MAPPED);
	renderer_write_material(0, render_material_data{});

	state->bone_buffer = gpu_allocate_memory(state->bone_capacity * sizeof(Mat4f));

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
}

u64 renderer_resource_transfer_syncval()
{
	return state->transfer_sync;
}

void renderer_resource_copy_async()
{
	auto transfer_time = gpu_semaphore_read_counter(state->transfer_semaphore);
	for(auto& chunk : state->streambuffer) {
		if(chunk.syncval <= transfer_time)
			chunk.head = 0;
	}

	if(!state->texwrites.len && !state->bufwrites.len)
		return;

	if(state->transfer_sync <= transfer_time)
		gpu_reset_command_allocator(state->transfer_alloc);

	auto cmd = gpu_record_commands(state->transfer_alloc);
	gpu_push_label(cmd, "uploads");

	for(auto& write : state->bufwrites)
		gpu_mem_copy(cmd, write.src, write.dst, write.size);

	state->bufwrites.len = 0;

	for(auto& write : state->texwrites) {
		gpu_texture_layout_transition(cmd, write.texture, GPU_STAGE_NONE, GPU_STAGE_TRANSFER, GPU_TEXTURE_LAYOUT_UNDEFINED, GPU_TEXTURE_LAYOUT_GENERAL);
		gpu_copy_to_texture(cmd, write.data, write.texture, write.num_mips, write.num_layers);
	}
	state->texwrites.len = 0;

	state->transfer_sync++;
	gpu_barrier(cmd, GPU_STAGE_TRANSFER, GPU_STAGE_ALL);
	gpu_emit_signal(cmd, GPU_STAGE_ALL, state->transfer_semaphore, state->transfer_sync);
	gpu_pop_label(cmd);
	gpu_submit(GPU_QUEUE_TRANSFER, cmd);
}

static streambuffer_chunk& stream_buffer_acquire(usize size)
{
	PENUMBRA_ASSERT(size <= streambuffer_chunk::size);

	// Buffer/image copies require offsets to be aligned to the texel block size.
	// 16 bytes covers every supported uncompressed and block-compressed format.
	static constexpr usize stream_buffer_alignment = 16u;

	auto next_head = [](u32 head)
	{
		return (static_cast<usize>(head) + (stream_buffer_alignment - 1u)) & ~(stream_buffer_alignment - 1u);
	};

	for(auto& chunk: state->streambuffer)
	{
		const usize aligned_head = next_head(chunk.head);
		if(aligned_head + size <= streambuffer_chunk::size) {
			chunk.head = static_cast<u32>(aligned_head);
			return chunk;
		}
	}

	array_push(&state->streambuffer, {
		gpu_allocate_memory(streambuffer_chunk::size, GPU_MEMORY_HOST, GPU_BUFFER_UPLOAD),
		0u, 0u
	});

	log_info("renderer: streambuffer size %zu KB", state->streambuffer.len * streambuffer_chunk::size / 1024);

	return state->streambuffer.back();
}

void renderer_staging_begin_frame(u32 frame)
{
	for(auto& chunk : state->frame_staging[frame])
		chunk.head = 0;

	state->staging_frame = frame;
	state->staging_chunk = 0;
}

static staging_chunk& staging_acquire(usize size)
{
	PENUMBRA_ASSERT(size <= staging_chunk::size);

	auto& chunks = state->frame_staging[state->staging_frame];
	if(chunks.len && state->staging_chunk < chunks.len && chunks[state->staging_chunk].head + size <= staging_chunk::size)
		return chunks[state->staging_chunk];

	array_push(&chunks, {
		gpu_allocate_memory(staging_chunk::size, GPU_MEMORY_HOST, GPU_BUFFER_UPLOAD),
		0u
	});

	state->staging_chunk = static_cast<u32>(chunks.len) - 1;
	return chunks.back();
}

bool renderer_staging_upload(GPUCommandBuffer cmd, GPUPointer dst, const void* src, usize size)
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

static u32 range_list_alloc(Array<resource_range>& ranges, u32 count)
{
	for(usize i = 0; i < ranges.len; i++) {
		if(ranges[i].len < count)
			continue;

		const u32 offset = ranges[i].base;
		ranges[i].base += count;
		ranges[i].len -= count;
		if(ranges[i].len == 0) {
			for(usize j = i + 1; j < ranges.len; j++)
				ranges[j - 1] = ranges[j];
			ranges.len--;
		}

		return offset;
	}

	return ~0u;
}

static void range_list_free(Array<resource_range>& ranges, u32 offset, u32 count)
{
	if(count == 0)
		return;

	u32 end = offset + count;

	usize first = 0;
	while(first < ranges.len && ranges[first].base < offset)
		first++;

	usize lo = first;
	if(lo > 0 && ranges[lo - 1].base + ranges[lo - 1].len >= offset) {
		lo--;
		offset = ranges[lo].base;
		if(ranges[lo].base + ranges[lo].len > end)
			end = ranges[lo].base + ranges[lo].len;
	}

	usize hi = first;
	while(hi < ranges.len && ranges[hi].base <= end) {
		const u32 range_end = ranges[hi].base + ranges[hi].len;
		if(range_end > end)
			end = range_end;
		hi++;
	}

	if(hi > lo) {
		ranges[lo] = {offset, end - offset};
		const usize removed = hi - lo - 1;
		if(removed) {
			for(usize j = hi; j < ranges.len; j++)
				ranges[j - removed] = ranges[j];
			ranges.len -= removed;
		}
		return;
	}

	array_push_uninit(&ranges, 1);
	for(usize j = ranges.len - 1; j > lo; j--)
		ranges[j] = ranges[j - 1];
	ranges[lo] = {offset, end - offset};
}

u32 renderer_geometry_reserve_vertices(u32 count)
{
	const u32 recycled = range_list_alloc(state->free_vertex_ranges, count);
	if(recycled != ~0u)
		return recycled;

	auto offset = state->geom_vertex_size;
	if(offset + count > state->geom_vertex_capacity) {
		log_warn("renderer: out of vertex memory");
		return ~0u;
	}

	state->geom_vertex_size += count;
	return offset;
}

u32 renderer_geometry_write_vertices(const geom_position_format* pos_data, const geom_uv_format* uv_data, const geom_nor_tan_format* nrm_data, u32 count)
{
	auto offset = state->geom_vertex_size;
	if(offset + count >= state->geom_vertex_capacity) {
		log_warn("renderer: out of vertex memory!");
		return offset;
	}

	auto syncval = state->transfer_sync + 1;

	{
		auto size = count * sizeof(geom_position_format);
		auto& stream_block = stream_buffer_acquire(size);
		memcpy(gpu_map_memory(stream_block.data + stream_block.head), pos_data, size);
		array_push(&state->bufwrites, {stream_block.data + stream_block.head, state->geometry_vertex_pos + (offset * sizeof(geom_position_format)), size});
		stream_block.head += size;
		stream_block.syncval = syncval;
	}

	{
		auto size = count * sizeof(geom_uv_format);
		auto& stream_block = stream_buffer_acquire(size);
		memcpy(gpu_map_memory(stream_block.data + stream_block.head), uv_data, size);
		array_push(&state->bufwrites, {stream_block.data + stream_block.head, state->geometry_vertex_uv + (offset * sizeof(geom_uv_format)), size});
		stream_block.head += size;
		stream_block.syncval = syncval;
	}

	{
		auto size = count * sizeof(geom_nor_tan_format);
		auto& stream_block = stream_buffer_acquire(size);
		memcpy(gpu_map_memory(stream_block.data + stream_block.head), nrm_data, size);
		array_push(&state->bufwrites, {stream_block.data + stream_block.head, state->geometry_vertex_nor_tan + (offset * sizeof(geom_nor_tan_format)), size});
		stream_block.head += size;
		stream_block.syncval = syncval;
	}

	state->geom_vertex_size += count;
	return offset;
}

u32 renderer_geometry_write_skinned(const geom_skinned_format* data, u32 count)
{
	auto offset = state->geom_skinned_vert_size;
	if(offset + count >= state->geom_skinned_vert_capacity) {	
		log_warn("renderer: out of skinned vertex memory!");
		return offset;
	}

	auto size = count * sizeof(geom_skinned_format);
	auto& stream_block = stream_buffer_acquire(size);
	memcpy(gpu_map_memory(stream_block.data + stream_block.head), data, size);
	array_push(&state->bufwrites, {stream_block.data + stream_block.head, state->geometry_skinned_vertex + (offset * sizeof(geom_skinned_format)), size});
	stream_block.head += size;
	stream_block.syncval = state->transfer_sync + 1;
	state->geom_skinned_vert_size += count;
	return offset;
}

u32 renderer_geometry_write_indices(const geom_index_format* data, u32 count)
{
	auto offset = state->geom_index_size;
	if(offset + count >= state->geom_index_capacity) {
		log_warn("renderer: out of index memory!");
		return offset;
	}

	auto size = count * sizeof(geom_index_format);
	auto& stream_block = stream_buffer_acquire(size);
	memcpy(gpu_map_memory(stream_block.data + stream_block.head), data, size);
	array_push(&state->bufwrites, {stream_block.data + stream_block.head, state->geometry_index + (offset * sizeof(geom_index_format)), size});
	stream_block.head += size;
	stream_block.syncval = state->transfer_sync + 1;
	state->geom_index_size += count;
	return offset;
}

u32 renderer_geometry_write_clusters(const geom_cluster_format* data, u32 count)
{
	auto offset = state->geom_cluster_size;
	if(offset + count >= state->geom_cluster_capacity) {
		log_warn("renderer: out of cluster memory!");
		return offset;
	}

	auto size = count * sizeof(geom_cluster_format);
	auto& stream_block = stream_buffer_acquire(size);
	memcpy(gpu_map_memory(stream_block.data + stream_block.head), data, size);
	array_push(&state->bufwrites, {stream_block.data + stream_block.head, state->geometry_cluster + (offset * sizeof(geom_cluster_format)), size});
	stream_block.head += size;
	stream_block.syncval = state->transfer_sync + 1;
	state->geom_cluster_size += count;
	return offset;
}

u32 renderer_geometry_write_lods(const geom_lod_format* data, u32 count)
{
	auto offset = state->geom_lod_size;
	if(offset + count >= state->geom_lod_capacity) {
		log_warn("renderer: out of lod memory!");
		return offset;
	}

	auto size = count * sizeof(geom_lod_format);
	auto& stream_block = stream_buffer_acquire(size);
	memcpy(gpu_map_memory(stream_block.data + stream_block.head), data, size);
	array_push(&state->bufwrites, {stream_block.data + stream_block.head, state->geometry_lod + (offset * sizeof(geom_lod_format)), size});
	stream_block.head += size;
	stream_block.syncval = state->transfer_sync + 1;
	state->geom_lod_size += count;
	return offset;
}

ResourceID renderer_create_runtime_geometry(const geometry_import_desc& desc)
{	
	geometry_resource tmp = r_internal_geom_import(desc);
	return resource_manager_create(RESOURCE_TYPE_GEOMETRY, {(const u8*)&tmp, sizeof(tmp)});
}

renderer_geometry_storage renderer_geometry_get_storage()
{
	return {
		state->geometry_vertex_pos,
		state->geometry_vertex_uv,
		state->geometry_vertex_nor_tan,
		state->geometry_skinned_vertex,
		state->geometry_index,
		state->geometry_cluster,
		state->geometry_lod
	};
}

void renderer_write_texture(GPUTexture texture, Slice<const u8> data, u32 num_mips, u32 num_layers)
{
	auto& stream_block = stream_buffer_acquire(data.len);
	memcpy(gpu_map_memory(stream_block.data + stream_block.head), data.data, data.len);
	array_push(&state->texwrites, {stream_block.data + stream_block.head, texture, num_mips, num_layers});
	stream_block.head += data.len;
	stream_block.syncval = state->transfer_sync + 1;
}

void renderer_write_material(u32 offset, const render_material_data& data)
{
	if(offset >= state->material_buffer_capacity) {
		log_warn("renderer_write_material: index [%u] out of range", offset);
		return;
	}

	memcpy(gpu_map_memory(state->material_buffer + offset * sizeof(render_material_data)), &data, sizeof(render_material_data));
}

void renderer_write_bones(u32 offset, const Mat4f* data, u16 count)
{
	if(static_cast<u64>(offset) + count > state->bone_capacity) {
		log_warn("renderer_write_bones: range [%u, %u) out of bone capacity [0, %u)",
			offset, offset + count, state->bone_capacity);
		return;
	}

	memcpy(state->cpu_bones.data + offset, data, sizeof(Mat4f) * count);
	state->bone_dirty_high = u32_max(state->bone_dirty_high, offset + count);
	state->bones_dirty = true;
}

bool renderer_bones_flush(GPUCommandBuffer cmd)
{
	if(!state->bones_dirty)
		return false;

	const usize bytes = state->bone_dirty_high * sizeof(Mat4f);
	const bool copied = renderer_staging_upload(cmd, state->bone_buffer, state->cpu_bones.data, bytes);

	state->bones_dirty = false;
	state->bone_dirty_high = 0;
	return copied;
}

renderer_skinned_geometry_instance renderer_geometry_instantiate_skin(u32 vertex_offset, u32 vertex_count, u16 bone_count)
{
	constexpr u32 failure = ~0u;

	if(bone_count == 0) {
		log_error("renderer: cannot instantiate skinned geometry without bones");
		return {failure, 0u, 0u, 0u, 0u};
	}

	const u32 new_vtx_offset = renderer_geometry_reserve_vertices(vertex_count);
	if(new_vtx_offset == failure) {
		log_error("renderer: out of vertex memory for skinned instance");
		return {failure, 0u, 0u, 0u, 0u};
	}

	u32 bone_offset = range_list_alloc(state->free_bone_ranges, bone_count);
	if(bone_offset == failure) {
		if(state->bone_size + bone_count > state->bone_capacity) {
			log_error("renderer: out of bone memory!");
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
