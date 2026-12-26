#pragma once

#include <penumbra/math/matrix.hpp>
#include <penumbra/math/vector.hpp>
#include <penumbra/gpu.hpp>
#include <penumbra/types.hpp>
#include <penumbra/renderer_geometry.hpp>
#include <penumbra/renderer_material.hpp>
#include <penumbra/resource.hpp>
#include <span>

namespace penumbra
{


struct renderer_geometry_storage
{
	GPUPointer vertex_pos;
	GPUPointer vertex_uv;
	GPUPointer vertex_nor_tan;
	GPUPointer vertex_skin;
	GPUPointer index;
	GPUPointer cluster;
	GPUPointer lod;
};

struct renderer_skinned_geometry_instance
{
	u32 bone_offset;
	u32 vertex_offset;
	u32 vertex_skinned_offset;
	u32 vertex_count;
	u32 bone_count;
};

void renderer_resource_state_init();
void renderer_resource_state_shutdown();
void renderer_resource_copy_async();

void renderer_staging_begin_frame(u32 frame);
bool renderer_staging_upload(GPUCommandBuffer cmd, GPUPointer dst, const void* src, size_t size);

u32 renderer_geometry_write_vertices(const geom_position_format* pos_data, const geom_uv_format* uv_data, const geom_nor_tan_format* nrm_data, u32 count);
u32 renderer_geometry_write_skinned(const geom_skinned_format* data, u32 count);
u32 renderer_geometry_write_indices(const geom_index_format* data, u32 count);
u32 renderer_geometry_write_clusters(const geom_cluster_format* data, u32 count);
u32 renderer_geometry_write_lods(const geom_lod_format* data, u32 count);
void renderer_write_bones(u32 offset, const mat4* data, u16 count);

renderer_skinned_geometry_instance renderer_geometry_instantiate_skin(u32 vertex_offset, u32 vertex_count, u16 bone_count);
void renderer_geometry_release_skin(const renderer_skinned_geometry_instance& sg);

renderer_geometry_storage renderer_geometry_get_storage();
GPUPointer renderer_material_get_storage();
GPUPointer renderer_bones_get_storage();

bool renderer_bones_flush(GPUCommandBuffer cmd);

}
