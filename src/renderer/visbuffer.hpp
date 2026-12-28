#pragma once

#include <penumbra/base.h>
#include <penumbra/config.hpp>
#include <penumbra/gpu.hpp>
#include <penumbra/transform.h>

namespace penumbra
{

struct visbuffer_cbuffer
{
	Mat4f camera;
	Mat4f view;
	Mat4f inv_proj;
	Mat4f inv_view;
	Vec4f cam_pos;

	GPUDevicePointer vertex_pos;
	GPUDevicePointer vertex_uv;
	GPUDevicePointer vertex_nor_tan;
	GPUDevicePointer geom_index;
	Vec2f res;
	Vec2f inv_res;
	Vec4f light_direction;
	Vec4f light_color;

	f32 exposure;
	f32 ambient_factor;
	u32 env_brdf_handle;
	u32 env_sky_handle;
	u32 env_irradiance_handle;
	u32 env_prefiltered_handle;

	f32 csm_cbias;
	f32 csm_nbias;
	f32 csm_scale;
	f32 csm_pcf_radius;

	f32 cascade_splits[4];
	u32 cascade_rts[4];
	GPUDevicePointer smap_data;

 	GPUDevicePointer point_lights;
        GPUDevicePointer spot_lights;
        GPUDevicePointer light_clusters;
        GPUDevicePointer light_counters;
        GPUDevicePointer point_light_indices;
        GPUDevicePointer spot_light_indices;
        GPUDevicePointer point_light_grid;
        GPUDevicePointer spot_light_grid;

	u32 point_light_count;
	u32 spot_light_count;
	f32 cluster_scale;
	f32 cluster_bias;
	Vec4f cluster_sizes;

	f32 znear;
	f32 zfar;
};

struct visibility_buffer
{
	GPUTexture texture;
	GPUTextureDescriptor descriptor;

	GPUExtent2D resolution;
	GPUPointer cbuffer[config::renderer_frames_in_flight];

	GPUTexture rt_payload0_tex;
	GPUTexture rt_payload1_tex;
	GPUTexture rt_payload2_tex;

	GPUTextureDescriptor rt_payload0;
	GPUTextureDescriptor rt_payload1;
	GPUTextureDescriptor rt_payload2;
};

void renderer_visbuffer_init(visibility_buffer& visbuffer);
void renderer_visbuffer_cleanup(visibility_buffer& visbuffer);

void renderer_visbuffer_init_rendertarget(visibility_buffer& visbuffer, GPUCommandBuffer cmd, GPUExtent2D resolution);
void renderer_visbuffer_cleanup_rendertarget(visibility_buffer& visbuffer);

void renderer_visbuffer_build(visibility_buffer& visbuffer, GPUCommandBuffer cmd, GPUTexture zbuffer);
void renderer_visbuffer_visualize(visibility_buffer& visbuffer, GPUCommandBuffer cmd, GPUTextureDescriptor& output);
void renderer_visbuffer_resolve(visibility_buffer& visbuffer, GPUCommandBuffer cmd, GPUTextureDescriptor& hdr_output);
void renderer_visbuffer_resolve_surfaces(visibility_buffer& visbuffer, GPUCommandBuffer cmd, GPUTextureDescriptor& hdr_output, GPUTextureDescriptor& depthbuffer);

}
