#include <renderer/brdf.h>
#include <penumbra/gpu.h>
#include <penumbra/renderer.h>
#include <penumbra/log.h>
#include <penumbra/base.h>

namespace penumbra
{

static GPUPipeline brdflut_pso;
static GPUTexture brdflut_tex;

static void renderer_brdf_create_pso()
{
	auto scratch = scratch_get();

	GPUFormat color_targets[] = {GPU_FORMAT_RG16_SFLOAT};
	brdflut_pso = gpu_create_graphics_pipeline(gpu_load_shader(scratch.arena, "engine://shaders/brdflut"), {
		.color_targets = Slice<const GPUFormat>{color_targets}
	});
	gpu_set_pipeline_debug_name(brdflut_pso, "brdflut");

	scratch_end(scratch);
}

GPUTextureDescriptor renderer_brdf_init()
{
	renderer_brdf_create_pso();

	log_info("renderer: generating BRDF lookup table: 512x512 1024 integration steps");
	brdflut_tex = gpu_create_texture({
		.dim = {512u, 512u, 1u},
		.format = GPU_FORMAT_RG16_SFLOAT,
		.usage = GPU_TEXTURE_SAMPLED | GPU_TEXTURE_COLOR_ATTACHMENT
	});
	gpu_set_texture_debug_name(brdflut_tex, "brdf_lut");
	auto descriptor = gpu_texture_view_descriptor(brdflut_tex, {.format = GPU_FORMAT_RG16_SFLOAT});
	
	auto cmd = gpu_record_commands(renderer_utility_allocator());
	gpu_push_label(cmd, "brdf init");
	gpu_texture_layout_transition(cmd, brdflut_tex, GPU_STAGE_NONE, GPU_STAGE_RASTER_COLOR_OUTPUT, GPU_TEXTURE_LAYOUT_UNDEFINED, GPU_TEXTURE_LAYOUT_GENERAL);

	GPURenderTarget color_targets[] = {{.texture = brdflut_tex}};
	gpu_begin_renderpass(cmd, {
		.color_targets = Slice<const GPURenderTarget>{color_targets}
	});

	gpu_set_pipeline(cmd, brdflut_pso);
	gpu_draw(cmd, nullptr, 3, 1, 0, 0);
	gpu_end_renderpass(cmd);

	gpu_barrier(cmd, GPU_STAGE_RASTER_COLOR_OUTPUT, GPU_STAGE_COMPUTE);
	gpu_pop_label(cmd);
	renderer_utility_submit(cmd);

	return descriptor;
}

void renderer_brdf_cleanup()
{
	gpu_destroy_texture(brdflut_tex);
	gpu_destroy_pipeline(brdflut_pso);
}

}
