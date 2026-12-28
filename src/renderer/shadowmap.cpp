#include <renderer/shadowmap.hpp>
#include <renderer/resource.hpp>
#include <renderer/timing.hpp>
#include <renderer/world.hpp>
#include <penumbra/renderer.hpp>
#include <penumbra/gpu.hpp>
#include <penumbra/shader.hpp>
#include <penumbra/math.h>
#include <penumbra/log.h>
#include <penumbra/base.h>
#include <penumbra/cvar.hpp>
#include <cstring>
#include <math.h>
#include <format>
#include <vector>

#include <tracy/Tracy.hpp>

namespace penumbra
{

static GPUPipeline shadowmap_opaque_pso;
static GPUPipeline shadowmap_alphamask_pso;
static GPUDepthStencilDesc shadow_ds;

constexpr u32 CSM_CASCADES = 3;

static cvar_t cvar_max_cascades
{
	.name = "r_csm_cascades",
	.type = CVAR_TYPE_INT,
	.int_defv = CSM_CASCADES
};

static cvar_t cvar_csm_lambda
{
	.name = "r_csm_lambda",
	.type = CVAR_TYPE_FLOAT,
	.float_defv = 0.7f
};

static cvar_t cvar_cbias
{
	.name = "r_csm_cbias",
	.type = CVAR_TYPE_FLOAT,
	.float_defv = 0.00125f
};

static cvar_t cvar_nbias
{
	.name = "r_csm_nbias",
	.type = CVAR_TYPE_FLOAT,
	.float_defv = 0.275f
};

static cvar_t cvar_pcf_radius
{
	.name = "r_csm_pcf",
	.type = CVAR_TYPE_FLOAT,
	.float_defv = 1.0f
};

static cvar_t cvar_csm_debug
{
	.name = "r_csm_debug",
	.type = CVAR_TYPE_INT,
	.int_defv = 0
};

void renderer_shadow_init(render_shadow_data& data)
{
	shadowmap_opaque_pso = gpu_create_graphics_pipeline(load_shader("engine://shaders/shadowmap_opaque"),
	{
		.depth_format = GPU_FORMAT_D16_UNORM
	});
	gpu_set_pipeline_debug_name(shadowmap_opaque_pso, "shadowmap_opaque");

	shadowmap_alphamask_pso = gpu_create_graphics_pipeline(load_shader("engine://shaders/shadowmap_alphamask"),
	{
		.depth_format = GPU_FORMAT_D16_UNORM
	});
	gpu_set_pipeline_debug_name(shadowmap_alphamask_pso, "shadowmap_alphamask");

	shadow_ds = GPUDepthStencilDesc
	{
		.depth_mode = GPU_DEPTH_READ | GPU_DEPTH_WRITE | GPU_DEPTH_CLAMP,
		.depth_test = GPU_COMPARE_OP_LESS
	};
	
	gpu_create_sampler
	({
		.mag_filter = GPU_FILTER_LINEAR,
		.min_filter = GPU_FILTER_LINEAR,
		.mip_filter = GPU_FILTER_LINEAR,
		.address_mode_u = GPU_ADDRESS_MODE_CLAMP_TO_BORDER,
		.address_mode_v = GPU_ADDRESS_MODE_CLAMP_TO_BORDER,
		.address_mode_w = GPU_ADDRESS_MODE_CLAMP_TO_BORDER,
		.compare_op = GPU_COMPARE_OP_LESS
	});

	cvar_register(&cvar_max_cascades);
	cvar_register(&cvar_csm_lambda);
	cvar_register(&cvar_cbias);
	cvar_register(&cvar_nbias);
	cvar_register(&cvar_pcf_radius);
	cvar_register(&cvar_csm_debug);

	data.smap_transforms = gpu_allocate_memory(sizeof(Mat4f) * 512 * 2, GPU_MEMORY_MAPPED);

	data.max_cascades = CSM_CASCADES; 
	data.cascades.resize(data.max_cascades);
	
	log_info("renderer_csm_init: %d cascades, %dx%d unorm16 shadowmap", data.max_cascades, CSM_DIM, CSM_DIM);	

	auto cmd = gpu_record_commands(renderer_utility_allocator());
	gpu_push_label(cmd, "shadow init");
	for(int i = 0; i < data.max_cascades; i++)
	{
		auto& cascade = data.cascades[i];
		cascade.dim = CSM_DIM;

		cascade.texture = gpu_create_texture
		({
			.dim = {cascade.dim, cascade.dim, 1u},
			.format = GPU_FORMAT_D16_UNORM,
			.usage = GPU_TEXTURE_SAMPLED | GPU_TEXTURE_DEPTH_STENCIL_ATTACHMENT
		});
		gpu_set_texture_debug_name(cascade.texture, std::format("shadow_cascade{}", i));

		cascade.descriptor = gpu_texture_view_descriptor(cascade.texture, {.format = GPU_FORMAT_D16_UNORM});
		cascade.render_view = renderer_create_view({.is_shadow = true});

		gpu_texture_layout_transition(cmd, cascade.texture, GPU_STAGE_NONE, GPU_STAGE_RASTER_DEPTH_OUTPUT, GPU_TEXTURE_LAYOUT_UNDEFINED, GPU_TEXTURE_LAYOUT_GENERAL);
	}
	gpu_pop_label(cmd);
	renderer_utility_submit(cmd);
}

void renderer_shadow_cleanup(render_shadow_data& data)
{
	for(auto& cascade : data.cascades)
	{
		gpu_destroy_texture(cascade.texture);
		gpu_free_descriptor(cascade.descriptor);
	}

	gpu_free_memory(data.smap_transforms);
	
	gpu_destroy_pipeline(shadowmap_alphamask_pso);
	gpu_destroy_pipeline(shadowmap_opaque_pso);
}

void renderer_shadow_update(render_shadow_data& data, const render_camera_data& main_camera, Vec3f light_dir)
{
	ZoneScoped;

	data.csm_lambda = std::max(0.0f, cvar_csm_lambda.float_v);
	data.csm_cbias = std::max(0.0f, cvar_cbias.float_v);
	data.csm_nbias = std::max(0.0f, cvar_nbias.float_v);
	data.csm_pcf_radius = std::max(0.0f, cvar_pcf_radius.float_v);
	data.csm_debug = u32(std::max(0, cvar_csm_debug.int_v));
	data.max_cascades = std::min(u32(std::max(0, cvar_max_cascades.int_v)), CSM_CASCADES);
	u32 maxc = data.max_cascades;

	Vec3f frustum_corners[8] =
	{
		Vec3f{-1.0f, 1.0f, 0.0f},
		Vec3f{1.0f, 1.0f, 0.0f},
		Vec3f{1.0f, -1.0f, 0.0f},
		Vec3f{-1.0f, -1.0f, 0.0f},
		Vec3f{-1.0f, 1.0f, 1.0f},
		Vec3f{1.0f, 1.0f, 1.0f},
		Vec3f{1.0f, -1.0f, 1.0f},
		Vec3f{-1.0f, -1.0f, 1.0f}
	};

	f32 range = main_camera.zfar - main_camera.znear;
       	f32 ratio = main_camera.zfar / main_camera.znear;

	f32 split_dist[4];

	for(u32 i = 0; i < maxc; i++)
	{	
		f32 p = (i + 1) / static_cast<f32>(maxc);
		f32 log = main_camera.znear * powf(ratio, p);
		f32 uniform = main_camera.znear + range * p;
		f32 d = data.csm_lambda * log + (1.0f - data.csm_lambda) * uniform;

		split_dist[i] = (d - main_camera.znear) / range;
	}

	/*
         * The default projection matrix for the main camera view
         * has its far plane set to infinity which will not work
         * for unprojecting the frustum corners.
         * Set a finite far plane corresponding to user settings.
         */
	Mat4f proj_finite = main_camera.proj;
	proj_finite[2][2] = main_camera.znear / range;
	proj_finite[3][2] = main_camera.znear * main_camera.zfar / range;

	Mat4f inv_cam = mat4f_inverse(mat4f_mul(proj_finite, main_camera.view));
	for(int i = 0; i < 8; i++)
	{
		Vec4f inv_corner = mat4f_mulv(inv_cam, Vec4f{frustum_corners[i], 1.0f});
		frustum_corners[i] = inv_corner.xyz / inv_corner.w;
	}
		
	Vec3f forward = light_dir;
	const Vec3f ref = std::abs(vec3f_dot(forward, vec3f_world_up())) > 0.999f
		? Vec3f{1.0f, 0.0f, 0.0f}
		: vec3f_world_up();
	Vec3f right = vec3f_normalize(vec3f_cross(forward, ref));
	Vec3f up = vec3f_normalize(vec3f_cross(right, forward));

	f32 prev_split_dist = 0.0f;
	for(u32 i = 0; i < maxc; i++)
	{
		auto& cascade = data.cascades[i];

		Vec3f fc_copy[8];
		for(int j = 0; j < 4; j++)
		{
			auto dist = frustum_corners[j] - frustum_corners[j + 4];
			fc_copy[j] = frustum_corners[j + 4] + (dist * split_dist[i]);
			fc_copy[j + 4] = frustum_corners[j + 4] + (dist * prev_split_dist);
		}
		prev_split_dist = split_dist[i];

		Vec3f fcenter = vec3f_zero();
		for(int i = 0; i < 8; i++)
			fcenter += fc_copy[i];

		fcenter /= 8.0f;

		f32 radius = 0.0f;
		for(int i = 0; i < 8; i++)
			radius = std::max(radius, vec3f_length(fc_copy[i] - fcenter));

		radius = ceilf(radius * 16.0f) / 16.0f;

		auto sp_point = mat4f_mulv(main_camera.proj, Vec4f{0.0f, 0.0f, -1.0f * (main_camera.znear + split_dist[i] * range), 1.0f});
		cascade.split_point = sp_point.z / sp_point.w;

		auto pos = fcenter - (light_dir * radius);

		f32 tX = vec3f_dot(pos, right);
		f32 tY = vec3f_dot(pos, up);
		f32 tZ = vec3f_dot(pos, forward);

		render_camera_data smap_camera
		{
			.view = {
				right.x,    right.y,    right.z,    -tX,
				up.x,       up.y,       up.z,       -tY,
				-forward.x, -forward.y, -forward.z,  tZ,
				      0.0f,       0.0f,       0.0f, 1.0f
			},
			.proj = mat4f_ortho(-radius, radius, -radius, radius, 0.0f, 2.0f * radius),
			.position = pos,
			.znear = 0.0f,
			.zfar = radius * 2.0f
		};

		auto cam_mtx = mat4f_mul(smap_camera.proj, smap_camera.view);
		Vec4f sorigin = mat4f_mulv(cam_mtx, Vec4f{0.0f, 0.0f, 0.0f, 1.0f});
		auto hres = static_cast<f32>(cascade.dim / 2);
		sorigin *= hres;
		Vec2f rorigin = Vec2f{roundf(sorigin.x - 0.5f) + 0.5f, roundf(sorigin.y - 0.5f) + 0.5f};
		Vec2f rounding = rorigin - Vec2f{sorigin.x, sorigin.y};
		rounding /= hres;

		Mat4f rounding_mtx = {
			1.0f, 0.0f, 0.0f, rounding.x,
			0.0f, 1.0f, 0.0f, rounding.y,
			0.0f, 0.0f, 1.0f, 0.0f,
			0.0f, 0.0f, 0.0f, 1.0f
		};

		auto mtx = mat4f_mul(rounding_mtx, cam_mtx);
		memcpy(gpu_map_memory(data.smap_transforms) + (i + 512 * renderer_gfx_frame_index()) * sizeof(Mat4f), &mtx, sizeof(Mat4f));
		renderer_update_view(cascade.render_view, smap_camera);
	}
}

void renderer_shadow_build(render_shadow_data& data, GPUCommandBuffer cmd)
{
	render_gpu_pass_begin(cmd, RENDER_GPU_PASS_SHADOW);

	auto geometry_storage = renderer_geometry_get_storage();

	struct ShaderData
	{
		GPUDevicePointer objects;
		GPUDevicePointer instances;
		GPUDevicePointer vertex_pos;
		GPUDevicePointer smap_data;
		u32 smap_index;
	} shader_data;
	shader_data.objects = gpu_host_to_device_pointer(renderer_world_get_objects());
	shader_data.vertex_pos = gpu_host_to_device_pointer(geometry_storage.vertex_pos);
	shader_data.smap_data = gpu_host_to_device_pointer(data.smap_transforms) + (512 * renderer_gfx_frame_index() * sizeof(Mat4f));

	struct AMShaderData
	{
		GPUDevicePointer objects;
		GPUDevicePointer instances;
		GPUDevicePointer materials;
		GPUDevicePointer vertex_pos;
		GPUDevicePointer vertex_uv;
		GPUDevicePointer smap_data;
		u32 smap_index;
	} am_shader_data;
	am_shader_data.objects = shader_data.objects;
	am_shader_data.materials = gpu_host_to_device_pointer(renderer_material_get_storage());
	am_shader_data.vertex_pos = shader_data.vertex_pos;
	am_shader_data.vertex_uv = gpu_host_to_device_pointer(geometry_storage.vertex_uv);
	am_shader_data.smap_data = shader_data.smap_data;

	gpu_bind_index_buffer(cmd, geometry_storage.index, GPU_INDEX_TYPE_U8);
	
	for(u32 i = 0; i < data.max_cascades; i++)
	{
		auto& cascade = data.cascades[i];

		gpu_begin_renderpass(cmd,
		{
			.depth_target =
			{
				.texture = cascade.texture,
				.load_op = GPU_LOAD_OP_CLEAR,
				.clear = 1.0f
			}
		});

		shader_data.smap_index = i;

		gpu_set_pipeline(cmd, shadowmap_opaque_pso);
		gpu_set_depth_stencil_state(cmd, shadow_ds);
		
		auto drawcall = renderer_world_get_mdi_drawcall(cascade.render_view, RENDER_BUCKET_DOUBLE_SIDED);
		shader_data.instances = gpu_host_to_device_pointer(drawcall.instances);
		gpu_draw_indexed_indirect_count(cmd, &shader_data, drawcall.commands, drawcall.counter, drawcall.max_instance_count);
		
		gpu_set_cullmode(cmd, GPU_CULLMODE_CW);
		drawcall = renderer_world_get_mdi_drawcall(cascade.render_view, RENDER_BUCKET_DEFAULT);
		gpu_draw_indexed_indirect_count(cmd, &shader_data, drawcall.commands, drawcall.counter, drawcall.max_instance_count);

		am_shader_data.smap_index = i;
		gpu_set_pipeline(cmd, shadowmap_alphamask_pso);

		drawcall = renderer_world_get_mdi_drawcall(cascade.render_view, RENDER_BUCKET_ALPHA_MASKED);
		am_shader_data.instances = gpu_host_to_device_pointer(drawcall.instances);
		gpu_draw_indexed_indirect_count(cmd, &am_shader_data, drawcall.commands, drawcall.counter, drawcall.max_instance_count);

		gpu_set_cullmode(cmd, GPU_CULLMODE_NONE);
		drawcall = renderer_world_get_mdi_drawcall(cascade.render_view, RENDER_BUCKET_ALPHA_MASKED_DOUBLE_SIDED);
		gpu_draw_indexed_indirect_count(cmd, &am_shader_data, drawcall.commands, drawcall.counter, drawcall.max_instance_count);
		
		gpu_end_renderpass(cmd);
	}

	render_gpu_pass_end(cmd, RENDER_GPU_PASS_SHADOW);
}

}
