#include <penumbra/renderer.h>
#include <penumbra/gpu.h>
#include <penumbra/window.h>
#include <penumbra/math.h>
#include <penumbra/ui.h>
#include <penumbra/cvar.h>
#include <penumbra/config.h>
#include <penumbra/log.h>
#include <penumbra/base.h>
#include <renderer/bloom.h>
#include <renderer/brdf.h>
#include <renderer/resource.h>
#include <renderer/shadowmap.h>
#include <renderer/timing.h>
#include <renderer/transparent.h>
#include <renderer/world.h>
#include <renderer/visbuffer.h>

#include <math.h>
#include <tracy/Tracy.hpp>

namespace penumbra
{

struct renderer_context_t
{
	Arena rt_arena;

	window_t window;

	u64 gfx_queue_frames[config::renderer_frames_in_flight];
	u64 compute_queue_frames[config::renderer_frames_in_flight];

	GPUCommandAllocator frame_alloc[config::renderer_frames_in_flight]{};
	GPUCommandAllocator utility_alloc;
	u64 utility_timeline;

	s32 frame_index;
	u32 frame_counter;

	GPUSemaphore swapchain_acquire[config::renderer_frames_in_flight];
	Array<GPUSemaphore> swapchain_present;

	GPUSwapchainImage cur_swapchain;
	GPUExtent2D last_render_resolution;
	GPUExtent2D render_resolution;
	GPUTexture output_rt;
	s32 tonemapper;
	GPUPipeline hdr_compose_pso;

	render_environment_data env;

	visibility_buffer visbuffer;
	Array<visbuffer_hook> vb_hooks;

	GPUTexture depthbuffer_tex;
	GPUTextureDescriptor depthbuffer;

	render_shadow_data shadow_data;

	GPUTexture hdrbuffer_tex;
	GPUTextureDescriptor hdrbuffer;
	GPUTextureDescriptor hdrbuffer_rw;

	GPUTextureDescriptor brdflut;

	render_bloom_data bloom_data;

	render_gpu_timings timings{};
	u32 timing_frame[config::renderer_frames_in_flight]{};
};

static renderer_context_t* renderer = nullptr;

static void set_pmode_cvar(cvar_t* cvar)
{
	gpu_swapchain_set_present_mode(GPUPresentMode(cvar->int_v));
}

static void set_wndmode_cvar(cvar_t* cvar)
{
	wm_set_fullscreen(renderer->window, cvar->int_v > 0);
}

static cvar_t vb_debug
{
	.name = "r_visbuffer_debug",
	.type = CVAR_TYPE_INT,
	.int_defv = 0,
};

static cvar_t vb_deferred
{
	.name = "r_visbuffer_deferred",
	.type = CVAR_TYPE_INT,
	.int_defv = 0
};

static cvar_t pr_mode
{
	.name = "r_present_mode",
	.type = CVAR_TYPE_INT,
	.int_defv = 2,
	.callback = set_pmode_cvar
};

static cvar_t wnd_mode
{
	.name = "r_fullscreen",
	.type = CVAR_TYPE_INT,
	.int_defv = 0,
	.callback = set_wndmode_cvar
};

static void renderer_gpu_report_hook(StringBuilder* sb)
{
	const u32 base = u32(renderer->frame_index) * RENDER_GPU_PASS_BANK_SIZE;
	str_builder_appendf(sb, "  frame slot %u (recorded frame %zu), timestamp bank %u..%u\n",
		renderer->frame_index, renderer->timing_frame[renderer->frame_index], base, base + RENDER_GPU_PASS_BANK_SIZE - 1);

	for(u32 i = 0; i < RENDER_GPU_PASS_COUNT; i++)
	{
		u64 begin_ns = 0;
		u64 end_ns = 0;
		u32 begin_avail = 0;
		u32 end_avail = 0;

		const bool begin_ok = gpu_read_timestamp(base + i * 2, begin_ns, begin_avail);
		const bool end_ok = gpu_read_timestamp(base + i * 2 + 1, end_ns, end_avail);
		
		auto pname = render_gpu_pass_name(render_gpu_pass(i));
		str_builder_appendf(sb, "  %-9.*s ", (int)pname.len, pname.data);

		if(!begin_ok || !end_ok)
			str_builder_appendf(sb, "timestamps unavailable\n");
		else if(begin_avail && end_avail)
			str_builder_appendf(sb, "ok (%.3f ms)\n", double(end_ns - begin_ns) / 1e6);
		else if(begin_avail)
			str_builder_appendf(sb, "not complete\n");
		else if(end_avail)
			str_builder_appendf(sb, "inconsistent (end written, begin not)\n");
		else
			str_builder_appendf(sb, "not reached\n");
	}
}

static void renderer_init_rendertargets()
{
	auto cmd = gpu_record_commands(renderer->utility_alloc);
	gpu_push_label(cmd, "rendertarget init");
	renderer_visbuffer_init_rendertarget(renderer->visbuffer, cmd, renderer->render_resolution);

	renderer->depthbuffer_tex = gpu_create_texture
	({
		.dim = {renderer->render_resolution.x, renderer->render_resolution.y, 1u},
		.format = GPU_FORMAT_D32_SFLOAT,
		.usage = GPU_TEXTURE_SAMPLED | GPU_TEXTURE_DEPTH_STENCIL_ATTACHMENT
	});
	renderer->depthbuffer = gpu_texture_view_descriptor(renderer->depthbuffer_tex, {.format = GPU_FORMAT_D32_SFLOAT});
	gpu_set_texture_debug_name(renderer->depthbuffer_tex, "depthbuffer");
	gpu_texture_layout_transition(cmd, renderer->depthbuffer_tex, GPU_STAGE_NONE, GPU_STAGE_RASTER_DEPTH_OUTPUT, GPU_TEXTURE_LAYOUT_UNDEFINED, GPU_TEXTURE_LAYOUT_GENERAL);

	renderer->hdrbuffer_tex = gpu_create_texture
	({
		.dim = {renderer->render_resolution.x, renderer->render_resolution.y, 1u},
		.format = GPU_FORMAT_B10GR11_UFLOAT,
		.usage = GPU_TEXTURE_SAMPLED | GPU_TEXTURE_STORAGE | GPU_TEXTURE_COLOR_ATTACHMENT
	});
	renderer->hdrbuffer = gpu_texture_view_descriptor(renderer->hdrbuffer_tex, {.format = GPU_FORMAT_B10GR11_UFLOAT});
	renderer->hdrbuffer_rw = gpu_rwtexture_view_descriptor(renderer->hdrbuffer_tex, {.format = GPU_FORMAT_B10GR11_UFLOAT});
	gpu_set_texture_debug_name(renderer->hdrbuffer_tex, "hdrbuffer");
	gpu_texture_layout_transition(cmd, renderer->hdrbuffer_tex, GPU_STAGE_NONE, GPU_STAGE_COMPUTE, GPU_TEXTURE_LAYOUT_UNDEFINED, GPU_TEXTURE_LAYOUT_GENERAL);

	renderer_bloom_init_rendertarget(&renderer->rt_arena, renderer->bloom_data, cmd, renderer->render_resolution / 4);

	gpu_pop_label(cmd);
	renderer_utility_submit(cmd);
}

static void renderer_cleanup_rendertargets()
{
	if(!renderer->last_render_resolution.x)
		return;

	renderer_bloom_cleanup_rendertarget(renderer->bloom_data);
	
	gpu_destroy_texture(renderer->hdrbuffer_tex);
	gpu_free_descriptor(renderer->hdrbuffer);
	gpu_free_descriptor(renderer->hdrbuffer_rw);

	gpu_destroy_texture(renderer->depthbuffer_tex);
	gpu_free_descriptor(renderer->depthbuffer);

	renderer_visbuffer_cleanup_rendertarget(renderer->visbuffer);

	renderer->rt_arena.pos = 0;
}

static void renderer_prepare_vb_pointers()
{
	auto geometry_storage = renderer_geometry_get_storage();
	
	for(int i = 0; i < config::renderer_frames_in_flight; i++)
	{
		visbuffer_cbuffer* vbconst = reinterpret_cast<visbuffer_cbuffer*>(gpu_map_memory(renderer->visbuffer.cbuffer[i]));
		
		vbconst->vertex_pos = gpu_host_to_device_pointer(geometry_storage.vertex_pos);
		vbconst->vertex_uv = gpu_host_to_device_pointer(geometry_storage.vertex_uv);
		vbconst->vertex_nor_tan = gpu_host_to_device_pointer(geometry_storage.vertex_nor_tan);
		vbconst->geom_index = gpu_host_to_device_pointer(geometry_storage.index);
		vbconst->env_brdf_handle = renderer->brdflut.handle;
	}
}

void renderer_init(Arena* arena, window_t wnd)
{
	gpu_init(arena);

	renderer = arena_push<renderer_context_t>(arena);
	renderer->window = wnd;
	renderer->tonemapper = 1;
	arena_carve(&renderer->rt_arena, arena, "render_target", 64 * 1024);

	cvar_register(&vb_debug);
	cvar_register(&vb_deferred);
	cvar_register(&pr_mode);
	cvar_register(&wnd_mode);

	gpu_set_report_hook(renderer_gpu_report_hook);
	gpu_swapchain_init(wnd);
	renderer->frame_index = 0;

	for(int i = 0; i < config::renderer_frames_in_flight; i++)
	{
		renderer->gfx_queue_frames[i] = 0;
		renderer->compute_queue_frames[i] = 0;

		renderer->swapchain_acquire[i] = gpu_create_semaphore(0, GPU_SEMAPHORE_BINARY);
		//FIXME:
		//gpu_set_semaphore_debug_name(renderer->swapchain_acquire[i], "swapchain_acquire");
		//gpu_set_semaphore_debug_name(renderer->swapchain_present[i], "swapchain_present");
	}

	renderer->swapchain_present = array_init<GPUSemaphore>(arena, 8);	
	for(u32 i = 0; i < 3; i++)	
		array_push(&renderer->swapchain_present, gpu_create_semaphore(0, GPU_SEMAPHORE_BINARY));

	for(int i = 0; i < config::renderer_frames_in_flight; i++)
		renderer->frame_alloc[i] = gpu_create_command_allocator(GPU_QUEUE_GRAPHICS);
	renderer->utility_alloc = gpu_create_command_allocator(GPU_QUEUE_GRAPHICS);

	renderer_resource_state_init(arena);
	imgui_backend_init(renderer->window, arena);

	auto& gpu_props = gpu_get_properties();
	if(!gpu_props.mesh_shader_support)
		log_warn("renderer: mesh shaders not supported, using legacy path");

	renderer_world_init(arena);
	renderer_create_view({.is_shadow = false});

	renderer_visbuffer_init(renderer->visbuffer);
	renderer->vb_hooks = array_init<visbuffer_hook>(arena, 8);

	renderer->brdflut = renderer_brdf_init();

	renderer_shadow_init(renderer->shadow_data);
	renderer_transparent_init();
	renderer_bloom_init(arena, renderer->bloom_data);

	auto scratch = scratch_get();

	GPUFormat hdr_compose_targets[] = {GPU_FORMAT_BGRA8_SRGB};
	renderer->hdr_compose_pso = gpu_create_graphics_pipeline(gpu_load_shader(scratch.arena, "engine://shaders/hdr_compose"),
	{
		.color_targets = Slice<const GPUFormat>{hdr_compose_targets}
	});
	gpu_set_pipeline_debug_name(renderer->hdr_compose_pso, "hdr_compose");

	scratch_end(scratch);

	renderer_prepare_vb_pointers();
}

void renderer_shutdown()
{
	gpu_wait_idle();
	renderer_cleanup_rendertargets();
	
	gpu_destroy_pipeline(renderer->hdr_compose_pso);

	renderer_bloom_cleanup(renderer->bloom_data);
	renderer_transparent_cleanup();
	renderer_shadow_cleanup(renderer->shadow_data);

	renderer_brdf_cleanup();

	renderer_visbuffer_cleanup(renderer->visbuffer);

	renderer_world_cleanup();

	imgui_backend_shutdown();

	renderer_resource_state_shutdown();
	for(int i = 0; i < config::renderer_frames_in_flight; i++)
	{
		gpu_destroy_command_allocator(renderer->frame_alloc[i]);
	}
	gpu_destroy_command_allocator(renderer->utility_alloc);

	gpu_set_report_hook(nullptr);
	renderer = nullptr;

	gpu_shutdown();
}

static void renderer_read_gpu_timings()
{
	const u32 base = u32(renderer->frame_index) * RENDER_GPU_PASS_BANK_SIZE;
	u64 ns[RENDER_GPU_PASS_BANK_SIZE];
	bool ready = true;

	for(u32 i = 0; i < RENDER_GPU_PASS_BANK_SIZE; i++)
		ready = gpu_read_timestamp(base + i, ns[i]) && ready;

	if(!ready)
		return;

	for(u32 i = 0; i < RENDER_GPU_PASS_COUNT; i++)
	{
		renderer->timings.ns[i][0] = ns[i * 2];
		renderer->timings.ns[i][1] = ns[i * 2 + 1];
	}

	renderer->timings.frame = renderer->timing_frame[renderer->frame_index];
}

void renderer_next_frame()
{
	ZoneScoped;

	if(!renderer->output_rt)
		renderer_update_render_resolution(wm_get_size(renderer->window));

	if(!renderer->render_resolution.x)
		return;

	if(renderer->render_resolution != renderer->last_render_resolution)
	{
		gpu_wait_idle();
		//gpu_wait_queue(GPU_QUEUE_GRAPHICS, renderer->gfx_queue_frames[renderer->frame_index]);

	  	//FIXME: defer old framebuffer destruction, no need to wait for queue idle
		renderer_cleanup_rendertargets();
		renderer_init_rendertargets();
		
		renderer->last_render_resolution = renderer->render_resolution;
	}

	renderer->frame_index = (renderer->frame_index + 1) % config::renderer_frames_in_flight;
	gpu_wait_queue(GPU_QUEUE_GRAPHICS, renderer->gfx_queue_frames[renderer->frame_index]);
	gpu_wait_queue(GPU_QUEUE_COMPUTE, renderer->compute_queue_frames[renderer->frame_index]);
	gpu_reset_command_allocator(renderer->frame_alloc[renderer->frame_index]);

	renderer_staging_begin_frame(renderer->frame_index);

	if(renderer->utility_timeline)
	{
		gpu_wait_queue(GPU_QUEUE_GRAPHICS, renderer->utility_timeline);
		renderer->utility_timeline = 0;
	}
	gpu_reset_command_allocator(renderer->utility_alloc);

	renderer_read_gpu_timings();
	renderer->cur_swapchain = gpu_swapchain_acquire_next(renderer->swapchain_acquire[renderer->frame_index]);
	while(renderer->swapchain_present.len < renderer->cur_swapchain.image_count) {
		array_push(&renderer->swapchain_present, gpu_create_semaphore(0, GPU_SEMAPHORE_BINARY));
	}
	renderer->frame_counter++;
}

GPUCommandAllocator renderer_utility_allocator()
{
	return renderer->utility_alloc;
}

u64 renderer_utility_submit(GPUCommandBuffer cmd)
{
	renderer->utility_timeline = gpu_submit(GPU_QUEUE_GRAPHICS, cmd);
	return renderer->utility_timeline;
}

static void renderer_prepare_visbuffer()
{
	ZoneScoped;

	Vec2f f_res{static_cast<f32>(renderer->render_resolution.x), static_cast<f32>(renderer->render_resolution.y)};

	auto* vbconst = reinterpret_cast<visbuffer_cbuffer*>(gpu_map_memory(renderer->visbuffer.cbuffer[renderer->frame_index]));
	vbconst->res = f_res;
	vbconst->inv_res = Vec2f{1.0f / f_res.x, 1.0f / f_res.y};
	vbconst->light_direction = Vec4f{renderer->env.light_direction, 0.0f};
	vbconst->light_color = Vec4f{renderer->env.light_color * renderer->env.light_intensity, 0.0f};
	vbconst->ambient_factor = renderer->env.ambient_intensity;
	vbconst->env_sky_handle = renderer->env.envmap.sky.handle;
	vbconst->env_irradiance_handle = renderer->env.envmap.irradiance.handle;
	vbconst->env_prefiltered_handle = renderer->env.envmap.prefiltered.handle;
	vbconst->csm_cbias = renderer->shadow_data.csm_cbias;
	vbconst->csm_nbias = renderer->shadow_data.csm_nbias;
	vbconst->csm_scale = 1.0f / f32(CSM_DIM);
	vbconst->csm_pcf_radius = renderer->shadow_data.csm_pcf_radius;
	
	for(int i = 0; i < 3; i++)
	{
		if(i < int(renderer->shadow_data.num_cascades))
		{
			vbconst->cascade_rts[i] = renderer->shadow_data.cascades[i].descriptor.handle;
			vbconst->cascade_splits[i] = renderer->shadow_data.cascades[i].split_point;
		}
		else
		{
			vbconst->cascade_splits[i] = -1.0f;
		}
	}

	vbconst->smap_data = gpu_host_to_device_pointer(renderer->shadow_data.smap_transforms) + (512 * renderer->frame_index * sizeof(Mat4f));
	vbconst->point_light_count = 0;
	vbconst->spot_light_count = 0;
	vbconst->cluster_sizes = Vec4f
	{
		ceilf(f32(renderer->render_resolution.x) / 16.0f),
		ceilf(f32(renderer->render_resolution.y) / 8.0f),
		f32(renderer->shadow_data.csm_debug),
		0.0f
	};
}

static void renderer_forward_passes(GPUCommandBuffer cmd)
{
	render_gpu_pass_begin(cmd, RENDER_GPU_PASS_FORWARD);

	gpu_begin_renderpass(cmd,
	{
		.color_targets = {
			{
			.texture = renderer->hdrbuffer_tex,
			.load_op = GPU_LOAD_OP_LOAD
			}
		},
		.depth_target =
		{
			.texture = renderer->depthbuffer_tex,
			.load_op = GPU_LOAD_OP_LOAD
		}
	});

	renderer_transparent_draw(renderer->visbuffer, cmd);

	gpu_end_renderpass(cmd);
	render_gpu_pass_end(cmd, RENDER_GPU_PASS_FORWARD);
}

struct HDRComposeData
{
	u32 hdrbuffer_handle;
	u32 bloombuffer_handle;
	s32 tonemapper;
};

static void renderer_hdr_compose(GPUCommandBuffer cmd)
{
	HDRComposeData shader_data;
	shader_data.hdrbuffer_handle = renderer->hdrbuffer.handle;
	shader_data.bloombuffer_handle = renderer->bloom_data.bloombuffer.handle;
	shader_data.tonemapper = renderer->tonemapper;

	gpu_set_pipeline(cmd, renderer->hdr_compose_pso);
	gpu_draw(cmd, &shader_data, 3, 1, 0, 0);
}

static void renderer_try_compose_output(GPUCommandBuffer cmd)
{
	if(!renderer->output_rt)
		return;

	GPURenderTarget color_targets[] = {
		{
			.texture = renderer->output_rt,
			.load_op = GPU_LOAD_OP_DONTCARE
		}
	};
	gpu_begin_renderpass(cmd,
	{
		.color_targets = Slice<const GPURenderTarget>{color_targets}
	});

	renderer_hdr_compose(cmd);
	gpu_end_renderpass(cmd);
	gpu_barrier(cmd, GPU_STAGE_RASTER_COLOR_OUTPUT, GPU_STAGE_FRAGMENT_SHADER);
}

static void renderer_try_compose_swapchain(GPUCommandBuffer cmd)
{
	if(renderer->output_rt)
		return;

	renderer_hdr_compose(cmd);
}

void renderer_process_frame(double dt)
{
	ZoneScoped;

	renderer_resource_copy_async();

	if(!renderer->render_resolution.x)
		return;

	PENUMBRA_ASSERT(renderer->cur_swapchain.texture);

	auto cmd = gpu_record_commands(renderer->frame_alloc[renderer->frame_index]);
	gpu_reset_timestamps(cmd, u32(renderer->frame_index) * RENDER_GPU_PASS_BANK_SIZE, RENDER_GPU_PASS_BANK_SIZE);
	render_gpu_pass_begin(cmd, RENDER_GPU_PASS_FRAME);
	renderer->timing_frame[renderer->frame_index] = renderer->frame_counter;

	gpu_wait_signal(cmd, GPU_STAGE_RASTER_COLOR_OUTPUT, renderer->swapchain_acquire[renderer->frame_index], 0);
	gpu_texture_layout_transition(cmd, renderer->cur_swapchain.texture, GPU_STAGE_RASTER_COLOR_OUTPUT, GPU_STAGE_RASTER_COLOR_OUTPUT, GPU_TEXTURE_LAYOUT_UNDEFINED, GPU_TEXTURE_LAYOUT_GENERAL);

	renderer_prepare_visbuffer();

	renderer_world_update(cmd);
	renderer_world_determine_visibility(cmd);

	renderer_visbuffer_build(renderer->visbuffer, cmd, renderer->depthbuffer_tex);
	renderer_shadow_build(renderer->shadow_data, cmd); 

	gpu_barrier(cmd, GPU_STAGE_RASTER_DEPTH_OUTPUT | GPU_STAGE_RASTER_COLOR_OUTPUT, GPU_STAGE_COMPUTE);
	auto drawinfo = renderer_world_get_drawcall(RENDER_VIEW_DEFAULT, RENDER_BUCKET_DEFAULT);
	visbuffer_data vbinfo
	{
		&renderer->visbuffer.descriptor,
		gpu_host_to_device_pointer(drawinfo.instances),
		gpu_host_to_device_pointer(renderer_world_get_objects()),
		renderer->render_resolution
	};
	for(auto& hook : renderer->vb_hooks)
		hook(cmd, vbinfo, renderer->frame_index);

	render_gpu_pass_begin(cmd, RENDER_GPU_PASS_RESOLVE);
	if(vb_debug.int_v)
		renderer_visbuffer_visualize(renderer->visbuffer, cmd, renderer->hdrbuffer_rw);
	else if(vb_deferred.int_v)
		renderer_visbuffer_resolve_surfaces(renderer->visbuffer, cmd, renderer->hdrbuffer_rw, renderer->depthbuffer);
	else
		renderer_visbuffer_resolve(renderer->visbuffer, cmd, renderer->hdrbuffer_rw);
	render_gpu_pass_end(cmd, RENDER_GPU_PASS_RESOLVE);

	gpu_barrier(cmd, GPU_STAGE_COMPUTE, GPU_STAGE_RASTER_COLOR_OUTPUT);

	renderer_forward_passes(cmd);

	gpu_barrier(cmd, GPU_STAGE_RASTER_COLOR_OUTPUT, GPU_STAGE_COMPUTE);

	renderer_bloom_process(renderer->bloom_data, cmd, renderer->hdrbuffer);

	gpu_barrier(cmd, GPU_STAGE_COMPUTE, GPU_STAGE_FRAGMENT_SHADER);

	render_gpu_pass_begin(cmd, RENDER_GPU_PASS_COMPOSE);
	renderer_try_compose_output(cmd);

	gpu_begin_renderpass(cmd,
	{
		.color_targets = {
			{
			.texture = renderer->cur_swapchain.texture,
			.load_op = GPU_LOAD_OP_DONTCARE
			}
		}
	});

	renderer_try_compose_swapchain(cmd);
	imgui_backend_render(cmd, dt);

	gpu_end_renderpass(cmd);
	render_gpu_pass_end(cmd, RENDER_GPU_PASS_COMPOSE);

	gpu_texture_layout_transition(cmd, renderer->cur_swapchain.texture, GPU_STAGE_RASTER_COLOR_OUTPUT, GPU_STAGE_ALL, GPU_TEXTURE_LAYOUT_GENERAL, GPU_TEXTURE_LAYOUT_PRESENT);
	render_gpu_pass_end(cmd, RENDER_GPU_PASS_FRAME);
	gpu_emit_signal(cmd, GPU_STAGE_ALL, renderer->swapchain_present[renderer->cur_swapchain.image_index], 0);
	auto gfx_sync = gpu_submit(GPU_QUEUE_GRAPHICS, cmd);
	renderer->gfx_queue_frames[renderer->frame_index] = gfx_sync;

	gpu_swapchain_present(GPU_QUEUE_GRAPHICS, renderer->swapchain_present[renderer->cur_swapchain.image_index]);
}

u32 renderer_gfx_frame_index()
{
	return renderer->frame_index;
}

const render_gpu_timings& renderer_gpu_timings()
{
	return renderer->timings;
}

GPUExtent2D renderer_get_render_resolution()
{
	return renderer->render_resolution;
}

void renderer_update_render_resolution(GPUExtent2D res)
{
	renderer->render_resolution = res;
}

void renderer_set_output_rendertarget(GPUTexture rt)
{
	renderer->output_rt = rt;
}

void renderer_update_camera(const render_camera_data& data)
{
	ZoneScoped;

	auto* vbconst = reinterpret_cast<visbuffer_cbuffer*>(gpu_map_memory(renderer->visbuffer.cbuffer[renderer->frame_index]));
	vbconst->camera = mat4f_mul(data.proj, data.view);
	vbconst->view = data.view;
	vbconst->inv_proj = mat4f_inverse(data.proj);
	vbconst->inv_view = mat4f_inverse(data.view);
	vbconst->cam_pos = Vec4f{data.position.x, data.position.y, data.position.z, 1.0f};
	vbconst->exposure = data.exposure;
	vbconst->cluster_scale = 24.0f / log2f(data.zfar / data.znear);
	vbconst->cluster_bias = -(24.0f * log2f(data.znear) / log2f(data.zfar / data.znear));
	vbconst->znear = data.znear;
	vbconst->zfar = data.zfar;

	renderer_update_view(RENDER_VIEW_DEFAULT, data);
	renderer_shadow_update(renderer->shadow_data, data, renderer->env.light_direction); 
}

void renderer_update_environment(const render_environment_data& data)
{
	renderer->env = data;
	renderer->env.light_direction = vec3f_normalize(renderer->env.light_direction);
}

void renderer_hook_visbuffer(const visbuffer_hook& hook)
{
	array_push(&renderer->vb_hooks, hook);
}

}
