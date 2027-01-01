#include <renderer/visbuffer.h>
#include <renderer/resource.h>
#include <renderer/timing.h>
#include <renderer/world.h>
#include <penumbra/gpu.h>
#include <penumbra/config.h>
#include <penumbra/base.h>
#include <penumbra/renderer.h>

namespace penumbra {

static GPUPipeline visbuffer_build_pso;
static GPUPipeline visbuffer_build_alphamask_pso;
static GPUPipeline visbuffer_visualize_cs;
static GPUPipeline visbuffer_resolve_cs;
static GPUPipeline visbuffer_surface_cs;
static GPUPipeline lighting_resolve_cs;
static GPUDepthStencilDesc vb_ds_reverse_z;

void renderer_visbuffer_init(visibility_buffer& visbuffer)
{
	auto scratch = scratch_get();

	GPUFormat color_targets[] = {GPU_FORMAT_R32_UINT};
	visbuffer_build_pso = gpu_create_graphics_pipeline(gpu_load_shader(scratch.arena, "engine://shaders/visbuffer_build_opaque"), {
		.color_targets = Slice<const GPUFormat>{color_targets},
		.depth_format = GPU_FORMAT_D32_SFLOAT
	});
	gpu_set_pipeline_debug_name(visbuffer_build_pso, "visbuffer_build_opaque");

	visbuffer_build_alphamask_pso = gpu_create_graphics_pipeline(gpu_load_shader(scratch.arena, "engine://shaders/visbuffer_build_alphamask"), {
		.color_targets = Slice<const GPUFormat>{color_targets},
		.depth_format = GPU_FORMAT_D32_SFLOAT
	});
	gpu_set_pipeline_debug_name(visbuffer_build_alphamask_pso, "visbuffer_build_alphamask");

	visbuffer_visualize_cs = gpu_create_compute_pipeline(gpu_load_shader(scratch.arena, "engine://shaders/visbuffer_visualize"));
	gpu_set_pipeline_debug_name(visbuffer_visualize_cs, "visbuffer_visualize");
	visbuffer_resolve_cs = gpu_create_compute_pipeline(gpu_load_shader(scratch.arena, "engine://shaders/visbuffer_resolve"));
	gpu_set_pipeline_debug_name(visbuffer_resolve_cs, "visbuffer_resolve");
	visbuffer_surface_cs = gpu_create_compute_pipeline(gpu_load_shader(scratch.arena, "engine://shaders/visbuffer_surface"));
	gpu_set_pipeline_debug_name(visbuffer_surface_cs, "visbuffer_surface");
	lighting_resolve_cs = gpu_create_compute_pipeline(gpu_load_shader(scratch.arena, "engine://shaders/lighting_resolve"));
	gpu_set_pipeline_debug_name(lighting_resolve_cs, "lighting_resolve");

	scratch_end(scratch);

	vb_ds_reverse_z = GPUDepthStencilDesc {
		.depth_mode = GPU_DEPTH_READ | GPU_DEPTH_WRITE,
		.depth_test = GPU_COMPARE_OP_GREATER
	};
	
	for(int i = 0; i < config::renderer_frames_in_flight; i++) {
		visbuffer.cbuffer[i] = gpu_allocate_memory(sizeof(visbuffer_cbuffer), GPU_MEMORY_MAPPED, GPU_BUFFER_UNIFORM);
	}
}

void renderer_visbuffer_cleanup(visibility_buffer& visbuffer)
{
	for(int i = 0; i < config::renderer_frames_in_flight; i++) {
		gpu_free_memory(visbuffer.cbuffer[i]);
	}
	
	gpu_destroy_pipeline(lighting_resolve_cs);
	gpu_destroy_pipeline(visbuffer_surface_cs);
	gpu_destroy_pipeline(visbuffer_resolve_cs);
	gpu_destroy_pipeline(visbuffer_visualize_cs);
	gpu_destroy_pipeline(visbuffer_build_alphamask_pso);
	gpu_destroy_pipeline(visbuffer_build_pso);
}

void renderer_visbuffer_init_rendertarget(visibility_buffer& visbuffer, GPUCommandBuffer cmd, GPUExtent2D resolution)
{
	visbuffer.resolution = resolution;
	visbuffer.texture = gpu_create_texture({
		.dim = {resolution.x, resolution.y, 1u},
		.format = GPU_FORMAT_R32_UINT,
		.usage = GPU_TEXTURE_SAMPLED | GPU_TEXTURE_COLOR_ATTACHMENT
	});

	visbuffer.descriptor = gpu_texture_view_descriptor(visbuffer.texture, {.format = GPU_FORMAT_R32_UINT});
	gpu_set_texture_debug_name(visbuffer.texture, "visbuffer");

	gpu_texture_layout_transition(cmd, visbuffer.texture, GPU_STAGE_NONE, GPU_STAGE_RASTER_COLOR_OUTPUT, GPU_TEXTURE_LAYOUT_UNDEFINED, GPU_TEXTURE_LAYOUT_GENERAL);

	visbuffer.rt_payload0_tex = gpu_create_texture({
		.dim = {resolution.x, resolution.y, 1u},
		.format = GPU_FORMAT_RGBA8_UNORM,
		.usage = GPU_TEXTURE_SAMPLED | GPU_TEXTURE_STORAGE
	});
	visbuffer.rt_payload0 = gpu_rwtexture_view_descriptor(visbuffer.rt_payload0_tex, {.format = GPU_FORMAT_RGBA8_UNORM});
	gpu_set_texture_debug_name(visbuffer.rt_payload0_tex, "visbuffer_payload0");

	gpu_texture_layout_transition(cmd, visbuffer.rt_payload0_tex, GPU_STAGE_NONE, GPU_STAGE_COMPUTE, GPU_TEXTURE_LAYOUT_UNDEFINED, GPU_TEXTURE_LAYOUT_GENERAL);

	visbuffer.rt_payload1_tex = gpu_create_texture({
		.dim = {resolution.x, resolution.y, 1u},
		.format = GPU_FORMAT_RGB10A2_UNORM,
		.usage = GPU_TEXTURE_SAMPLED | GPU_TEXTURE_STORAGE
	});
	visbuffer.rt_payload1 = gpu_rwtexture_view_descriptor(visbuffer.rt_payload1_tex, {.format = GPU_FORMAT_RGB10A2_UNORM});
	gpu_set_texture_debug_name(visbuffer.rt_payload1_tex, "visbuffer_payload1");

	gpu_texture_layout_transition(cmd, visbuffer.rt_payload1_tex, GPU_STAGE_NONE, GPU_STAGE_COMPUTE, GPU_TEXTURE_LAYOUT_UNDEFINED, GPU_TEXTURE_LAYOUT_GENERAL);

	visbuffer.rt_payload2_tex = gpu_create_texture({
		.dim = {resolution.x, resolution.y, 1u},
		.format = GPU_FORMAT_RGBA8_UNORM,
		.usage = GPU_TEXTURE_SAMPLED | GPU_TEXTURE_STORAGE
	});
	visbuffer.rt_payload2 = gpu_rwtexture_view_descriptor(visbuffer.rt_payload2_tex, {.format = GPU_FORMAT_RGBA8_UNORM});
	gpu_set_texture_debug_name(visbuffer.rt_payload2_tex, "visbuffer_payload2");

	gpu_texture_layout_transition(cmd, visbuffer.rt_payload2_tex, GPU_STAGE_NONE, GPU_STAGE_COMPUTE, GPU_TEXTURE_LAYOUT_UNDEFINED, GPU_TEXTURE_LAYOUT_GENERAL);
}

void renderer_visbuffer_cleanup_rendertarget(visibility_buffer& visbuffer)
{
	gpu_destroy_texture(visbuffer.texture);
	gpu_free_descriptor(visbuffer.descriptor);	

	gpu_destroy_texture(visbuffer.rt_payload0_tex);
	gpu_free_descriptor(visbuffer.rt_payload0);

	gpu_destroy_texture(visbuffer.rt_payload1_tex);
	gpu_free_descriptor(visbuffer.rt_payload1);

	gpu_destroy_texture(visbuffer.rt_payload2_tex);
	gpu_free_descriptor(visbuffer.rt_payload2);
}

void renderer_visbuffer_build(visibility_buffer& visbuffer, GPUCommandBuffer cmd, GPUTexture zbuffer)
{
	render_gpu_pass_begin(cmd, RENDER_GPU_PASS_PREPASS);

	auto geometry_storage = renderer_geometry_get_storage();

	struct VBBuildData {
		GPUDevicePointer objects;
		GPUDevicePointer instances;
	} shader_data;

	struct VBBuildAlphaData {
		GPUDevicePointer objects;
		GPUDevicePointer instances;
		GPUDevicePointer materials;
	} am_shader_data;
	
	shader_data.objects = gpu_host_to_device_pointer(renderer_world_get_objects());

	am_shader_data.objects = shader_data.objects;
	am_shader_data.materials = gpu_host_to_device_pointer(renderer_material_get_storage());

	GPURenderTarget color_targets[] = {
		{
			.texture = visbuffer.texture,
			.load_op = GPU_LOAD_OP_CLEAR
		}
	};
	gpu_begin_renderpass(cmd, {
		.color_targets = Slice<const GPURenderTarget>{color_targets},
		.depth_target = {
			.texture = zbuffer,
			.load_op = GPU_LOAD_OP_CLEAR
		}
	});

	gpu_set_pipeline(cmd, visbuffer_build_pso);
	gpu_set_cullmode(cmd, GPU_CULLMODE_CW);
	gpu_set_depth_stencil_state(cmd, vb_ds_reverse_z);
	gpu_write_cbuffer_descriptor(cmd, visbuffer.cbuffer[renderer_gfx_frame_index()]);

	gpu_bind_index_buffer(cmd, geometry_storage.index, GPU_INDEX_TYPE_U8);
	auto drawcall = renderer_world_get_mdi_drawcall(RENDER_VIEW_DEFAULT, RENDER_BUCKET_DEFAULT);
	shader_data.instances = gpu_host_to_device_pointer(drawcall.instances);
	gpu_draw_indexed_indirect_count(cmd, &shader_data, drawcall.commands, drawcall.counter, drawcall.max_instance_count);

	gpu_set_cullmode(cmd, GPU_CULLMODE_NONE);
	drawcall = renderer_world_get_mdi_drawcall(RENDER_VIEW_DEFAULT, RENDER_BUCKET_DOUBLE_SIDED);
	gpu_draw_indexed_indirect_count(cmd, &shader_data, drawcall.commands, drawcall.counter, drawcall.max_instance_count);

	gpu_set_pipeline(cmd, visbuffer_build_alphamask_pso);
	gpu_set_depth_stencil_state(cmd, vb_ds_reverse_z);
	gpu_write_cbuffer_descriptor(cmd, visbuffer.cbuffer[renderer_gfx_frame_index()]);

	drawcall = renderer_world_get_mdi_drawcall(RENDER_VIEW_DEFAULT, RENDER_BUCKET_ALPHA_MASKED_DOUBLE_SIDED);
	am_shader_data.instances = gpu_host_to_device_pointer(drawcall.instances);
	gpu_draw_indexed_indirect_count(cmd, &am_shader_data, drawcall.commands, drawcall.counter, drawcall.max_instance_count);

	gpu_set_cullmode(cmd, GPU_CULLMODE_CW);
	drawcall = renderer_world_get_mdi_drawcall(RENDER_VIEW_DEFAULT, RENDER_BUCKET_ALPHA_MASKED);
	gpu_draw_indexed_indirect_count(cmd, &am_shader_data, drawcall.commands, drawcall.counter, drawcall.max_instance_count);

	gpu_end_renderpass(cmd);

	render_gpu_pass_end(cmd, RENDER_GPU_PASS_PREPASS);
}

void renderer_visbuffer_visualize(visibility_buffer& visbuffer, GPUCommandBuffer cmd, GPUTextureDescriptor& output)
{
	gpu_set_pipeline(cmd, visbuffer_visualize_cs);

	struct VBVisualizeData {
		GPUDevicePointer instances;
		GPUExtent2D res;
		u32 visbuffer;
		u32 output;
	} shader_data;

	auto drawdata = renderer_world_get_drawcall(RENDER_VIEW_DEFAULT, RENDER_BUCKET_DEFAULT);
	shader_data.instances = gpu_host_to_device_pointer(drawdata.instances);
	shader_data.res = visbuffer.resolution;
	shader_data.visbuffer = visbuffer.descriptor.handle;
	shader_data.output = output.handle;
	gpu_dispatch(cmd, &shader_data, {(visbuffer.resolution.x + 7u) / 8u, (visbuffer.resolution.y + 7u) / 8u, 1u});
}

void renderer_visbuffer_resolve(visibility_buffer& visbuffer, GPUCommandBuffer cmd, GPUTextureDescriptor& hdr_output)
{
	gpu_set_pipeline(cmd, visbuffer_resolve_cs);
	gpu_write_cbuffer_descriptor(cmd, visbuffer.cbuffer[renderer_gfx_frame_index()]);

	struct VBResolveData {
		GPUDevicePointer instances;
		GPUDevicePointer objects;
		GPUDevicePointer materials;
		GPUDevicePointer clusters;
		u32 visbuffer;
		u32 output;
	} shader_data;

	auto drawdata = renderer_world_get_drawcall(RENDER_VIEW_DEFAULT, RENDER_BUCKET_DEFAULT);

	shader_data.instances = gpu_host_to_device_pointer(drawdata.instances);
       	shader_data.objects = gpu_host_to_device_pointer(renderer_world_get_objects());
	shader_data.materials = gpu_host_to_device_pointer(renderer_material_get_storage());
	shader_data.clusters = gpu_host_to_device_pointer(renderer_geometry_get_storage().cluster);
	shader_data.visbuffer = visbuffer.descriptor.handle;
	shader_data.output = hdr_output.handle;

	gpu_dispatch(cmd, &shader_data, {(visbuffer.resolution.x + 7u) / 8u, (visbuffer.resolution.y + 7u) / 8u, 1u});
}	

void renderer_visbuffer_resolve_surfaces(visibility_buffer& visbuffer, GPUCommandBuffer cmd, GPUTextureDescriptor& hdr_output, GPUTextureDescriptor& depthbuffer)
{
	gpu_set_pipeline(cmd, visbuffer_surface_cs);
	gpu_write_cbuffer_descriptor(cmd, visbuffer.cbuffer[renderer_gfx_frame_index()]);

	struct VBResolveData {
		GPUDevicePointer instances;
		GPUDevicePointer objects;
		GPUDevicePointer materials;
		GPUDevicePointer clusters;
		u32 visbuffer;
		u32 rt_payload0;
		u32 rt_payload1;
		u32 rt_payload2;
	} shader_data;

	auto drawdata = renderer_world_get_drawcall(RENDER_VIEW_DEFAULT, RENDER_BUCKET_DEFAULT);

	shader_data.instances = gpu_host_to_device_pointer(drawdata.instances);
	shader_data.objects = gpu_host_to_device_pointer(renderer_world_get_objects());
	shader_data.materials = gpu_host_to_device_pointer(renderer_material_get_storage());
	shader_data.clusters = gpu_host_to_device_pointer(renderer_geometry_get_storage().cluster);
	shader_data.visbuffer = visbuffer.descriptor.handle;
	shader_data.rt_payload0 = visbuffer.rt_payload0.handle;
	shader_data.rt_payload1 = visbuffer.rt_payload1.handle;
	shader_data.rt_payload2 = visbuffer.rt_payload2.handle;

	gpu_dispatch(cmd, &shader_data, {(visbuffer.resolution.x + 7u) / 8u, (visbuffer.resolution.y + 7u) / 8u, 1u});

	gpu_barrier(cmd, GPU_STAGE_COMPUTE, GPU_STAGE_COMPUTE);

	gpu_set_pipeline(cmd, lighting_resolve_cs);
	gpu_write_cbuffer_descriptor(cmd, visbuffer.cbuffer[renderer_gfx_frame_index()]);

	struct LResolveData {
		u32 rt_payload0;
		u32 rt_payload1;
		u32 rt_payload2;
		u32 depth;
		u32 output;
	} lshader_data;

	lshader_data.rt_payload0 = visbuffer.rt_payload0.handle;
	lshader_data.rt_payload1 = visbuffer.rt_payload1.handle;
	lshader_data.rt_payload2 = visbuffer.rt_payload2.handle;
	lshader_data.depth = depthbuffer.handle;
	lshader_data.output = hdr_output.handle;

	gpu_dispatch(cmd, &lshader_data, {(visbuffer.resolution.x + 7u) / 8u, (visbuffer.resolution.y + 7u) / 8u, 1u});
}

}
