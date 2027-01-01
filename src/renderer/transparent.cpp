#include <renderer/transparent.h>
#include <renderer/resource.h>
#include <renderer/visbuffer.h>
#include <renderer/world.h>
#include <penumbra/gpu.h>
#include <penumbra/renderer.h>
#include <penumbra/base.h>

namespace penumbra {

static GPUPipeline transparent_pbr_pso;
static GPUDepthStencilDesc reverse_z_transparent;

void renderer_transparent_init()
{
	GPUBlendDesc alpha_blend_state {
		.src_color_factor = GPU_BLEND_FACTOR_ONE,
		.dst_color_factor = GPU_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, 
		.src_alpha_factor = GPU_BLEND_FACTOR_ONE,
		.dst_alpha_factor = GPU_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA
	};	

	auto scratch = scratch_get();

	GPUFormat color_targets[] = {GPU_FORMAT_B10GR11_UFLOAT};
	transparent_pbr_pso = gpu_create_graphics_pipeline(gpu_load_shader(scratch.arena, "engine://shaders/transparent_PBR"), {
		.color_targets = Slice<const GPUFormat>{color_targets},
		.depth_format = GPU_FORMAT_D32_SFLOAT,
		.blendstate = &alpha_blend_state
	});
	gpu_set_pipeline_debug_name(transparent_pbr_pso, "transparent_PBR");

	scratch_end(scratch);

	reverse_z_transparent = GPUDepthStencilDesc {
		.depth_mode = GPU_DEPTH_READ,
		.depth_test = GPU_COMPARE_OP_GREATER
	};	
}

void renderer_transparent_cleanup()
{
	gpu_destroy_pipeline(transparent_pbr_pso);
}

void renderer_transparent_draw(visibility_buffer& visbuffer, GPUCommandBuffer cmd)
{
	struct TransparentPSOData {
		GPUDevicePointer objects;
		GPUDevicePointer instances;
		GPUDevicePointer materials;
	} shader_data;
	shader_data.objects = gpu_host_to_device_pointer(renderer_world_get_objects());
	shader_data.materials = gpu_host_to_device_pointer(renderer_material_get_storage());
	
	gpu_set_pipeline(cmd, transparent_pbr_pso);
	gpu_set_cullmode(cmd, GPU_CULLMODE_CW);
	gpu_set_depth_stencil_state(cmd, reverse_z_transparent);
	gpu_write_cbuffer_descriptor(cmd, visbuffer.cbuffer[renderer_gfx_frame_index()]);
	gpu_bind_index_buffer(cmd, renderer_geometry_get_storage().index, GPU_INDEX_TYPE_U8);

	auto drawcall = renderer_world_get_mdi_drawcall(RENDER_VIEW_DEFAULT, RENDER_BUCKET_TRANSPARENT);
	shader_data.instances = gpu_host_to_device_pointer(drawcall.instances);
	gpu_draw_indexed_indirect_count(cmd, &shader_data, drawcall.commands, drawcall.counter, drawcall.max_instance_count);

	gpu_set_cullmode(cmd, GPU_CULLMODE_NONE);
	drawcall = renderer_world_get_mdi_drawcall(RENDER_VIEW_DEFAULT, RENDER_BUCKET_TRANSPARENT_DOUBLE_SIDED);
	gpu_draw_indexed_indirect_count(cmd, &shader_data, drawcall.commands, drawcall.counter, drawcall.max_instance_count);
}

}

