#pragma once

#include <penumbra/renderer.h>
#include <penumbra/gpu.h>
#include <penumbra/base.h>
#include <penumbra/math.h>

namespace penumbra {

constexpr u32 CSM_DIM = 1536u;
constexpr usize CSM_MAX_CASCADES = 4;

struct render_csm_cascade
{
	GPUTexture texture;
	GPUTextureDescriptor descriptor;
	renderViewID render_view;
	u32 dim;
	f32 split_point;

	Mat4f proj;
	Mat4f view;
};

struct render_shadow_data
{
	u32 num_cascades{3u};
	f32 csm_lambda{0.7f};
	f32 csm_cbias{0.00125f};
	f32 csm_nbias{0.275f};
	f32 csm_pcf_radius{1.0f};
	u32 csm_debug{0u};

	render_csm_cascade cascades[CSM_MAX_CASCADES];	
	GPUPointer smap_transforms;
};

void renderer_shadow_init(render_shadow_data& data);
void renderer_shadow_cleanup(render_shadow_data& data);

void renderer_shadow_update(render_shadow_data& data, const render_camera_data& main_camera, Vec3f light_dir);
void renderer_shadow_build(render_shadow_data& data, GPUCommandBuffer cmd);

}
