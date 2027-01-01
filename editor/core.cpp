#include <core.hpp>
#include <world/state.hpp>
#include <world/envmap.hpp>
#include <world/components/animation.hpp>
#include <world/components/camera.hpp>
#include <world/components/lights.hpp>
#include <world/components/render.hpp>
#include <world/components/physics.hpp>
#include <widgets/widget.hpp>
#include <widgets/console.hpp>
#include <widgets/inspector.hpp>
#include <widgets/viewport.hpp>
#include <widgets/scenegraph.hpp>

#include <penumbra/cvar.h>
#include <penumbra/gpu.h>
#include <penumbra/log.h>
#include <penumbra/math.h>
#include <penumbra/transform.h>
#include <penumbra/physics.h>
#include <penumbra/renderer.h>
#include <penumbra/resource.h>
#include <penumbra/window.h>
#include <penumbra/ui.h>
#include <penumbra/anim.hpp>
#include <penumbra/vfs.h>
#include <penumbra/file.h>
#include <penumbra/world/manifest.h>

#include <tracy/Tracy.hpp>

#include <math.h>

namespace penumbra
{

namespace
{

String manifest_path_for_package(Arena* arena, String input)
{
	const String stem = vfs_path_stem(arena, input);
	return str_pushf(arena, STR_PRI "://world.manifest", STR_FMT(stem));
}

bool string_ends_with(String str, String suffix)
{
	if(str.len < suffix.len)
		return false;
	return memcmp(str.data + str.len - suffix.len, suffix.data, suffix.len) == 0;
}

String resolve_manifest_input(Arena* arena, String input)
{
	const String raw = input;
	usize scheme_pos = STR_NPOS;
	for(usize i = 0; i + 2 < raw.len; i++)
	{
		if(raw.data[i] == ':' && raw.data[i + 1] == '/' && raw.data[i + 2] == '/')
		{
			scheme_pos = i;
			break;
		}
	}

	if(scheme_pos != STR_NPOS)
	{
		const String package{raw.data, scheme_pos};
		if(package.len > 0)
		{
			const String pkg = str_pushf(arena, STR_PRI ".pkg", STR_FMT(package));
			if(file_is_regular(pkg))
				vfs_mount(pkg);
		}
		return input;
	}

	if(string_ends_with(raw, ".pkg"))
	{
		vfs_mount(input);
		return manifest_path_for_package(arena, input);
	}

	// Accept a bare package stem such as "qmv2_arena" as well as a .pkg path.
	const String package = str_pushf(arena, STR_PRI ".pkg", STR_FMT(input));
	if(file_is_regular(package))
	{
		vfs_mount(package);
		return manifest_path_for_package(arena, input);
	}

	if(path_is_directory(input))
	{
		const String manifest = str_pushf(arena, STR_PRI "/world.manifest", STR_FMT(input));
		if(file_is_regular(manifest))
			return manifest;
	}

	return input;
}

u32 load_manifest_meshes(WorldState& world, const world_manifest& manifest, String manifest_path)
{
	u32 loaded = 0;

	for(u32 i = 0; i < manifest.header.mesh_count; i++)
	{
		const world_staticmesh_entry& entry = manifest.meshes[i];

		const String geometry_ref = world_manifest_path(manifest, entry.geometry);
		if(geometry_ref.len == 0)
		{
			log_error("editor: manifest mesh %u has an empty geometry path", i);
			continue;
		}

		const String geometry_path = vfs_resolve_relative(world.arena, manifest_path, geometry_ref);
		const ResourceID geometry_id = resource_manager_load(geometry_path);
		if(!resource_manager_get(geometry_id, RESOURCE_TYPE_GEOMETRY))
		{
			log_error("editor: failed to load manifest mesh %u geometry [" STR_PRI "]", i, STR_FMT(geometry_ref));
			continue;
		}

		ResourceID material_id{};
		const String material_ref = world_manifest_path(manifest, entry.material);
		if(material_ref.len != 0)
		{
			const String material_path = vfs_resolve_relative(world.arena, manifest_path, material_ref);
			material_id = resource_manager_load(material_path);
			if(!resource_manager_get(material_id, RESOURCE_TYPE_MATERIAL))
			{
				log_warn("editor: failed to load manifest mesh %u material [" STR_PRI "]", i, STR_FMT(material_ref));
				material_id = ResourceID{};
			}
		}

		const renderObjectID renderer_id = renderer_world_insert_object
		({
			.transform = entry.transform,
			.geometry = geometry_id,
			.material = material_id
		});

		if(!renderer_id)
		{
			log_error("editor: failed to insert manifest mesh %u into renderer", i);
			continue;
		}

		//FIXME: mat4f decompose
		/*const auto [translation, rotation, scale] = decompose(entry.transform);
		const ecs::entity entity = world.spawn(str_pushf(arena, "mesh_%u", i));
		world.entities.get<Transform>(entity) = Transform{translation, rotation, scale};
		add_entity_as_child(world.entities, world.root, entity);
		world.entities.emplace<render_object_component>(entity, geometry_id, material_id, renderer_id);*/
		loaded++;
	}

	return loaded;
}

}

Editor::Editor(window_t wnd, WorldState* ws, Arena* arena, int argc, const char** argv)
	: window{wnd}, world{ws}, arena{arena},
	  widget_viewport{&framebuffer, ws},
	  widget_scenegraph{ws},
	  widget_inspector{ws},
	  widget_console{arena}
{
	imgui_add_hook([](void* userdata){ static_cast<Editor*>(userdata)->draw_ui(); }, this);

	create_rendertarget();

	String def_prefab = "bistrov2";
	if(argc >= 2)
		def_prefab = str_from_cstr(argv[1]);

	const String manifest_path = resolve_manifest_input(arena, def_prefab);
	const world_manifest manifest = world_load_manifest(manifest_path);
	if(manifest.meshes)
	{
		const u32 loaded = load_manifest_meshes(*world, manifest, manifest_path);
		log_info("editor: spawned %u of %u manifest meshes", loaded, manifest.header.mesh_count);
	}
/*
	qmap_import_context import_ctx{world};
	import_qmap(import_ctx, def_prefab);*/
	//load_prefab(*world, def_prefab);
}

Editor::~Editor()
{
	gpu_destroy_texture(framebuffer_tex);
}

void Editor::fixed_update(double dt)
{
	ZoneScoped;
}

void Editor::variable_update(double dt)
{
	ZoneScoped;

	auto vp_size = widget_viewport.widget.get_size();
	if(vp_size.x && vp_size.y)
	{
		renderer_update_render_resolution(vp_size);

		if(last_vp_size != vp_size)
		{
			last_vp_size = vp_size;

			gpu_wait_idle();
			gpu_free_descriptor(framebuffer);
			gpu_destroy_texture(framebuffer_tex);

			create_rendertarget();
		}
	}

	widget_viewport.update_render_target(&framebuffer);
	renderer_set_output_rendertarget(framebuffer_tex);

	world->update_transforms();
	update_main_camera();
	update_env();

	for(auto [entity, anim] : world->entities.view<animation_component>().each())
	{
		if(!resource_id_handle(anim.animation))
			continue;

		auto* res = (animation_resource*)resource_manager_get(anim.animation, RESOURCE_TYPE_ANIMATION);

		if(anim.running)
			anim.cur_time += dt;

		if(anim.cur_time > res->end_time)
		{
			if(!anim.loop)
				anim.running = false;

			anim.cur_time -= res->end_time;
		}
	}

	Transform tmp_bone_ls[64];
	Mat4f tmp_bone_ws[64];

	for(auto [entity, transform, r_obj, r_skel] : world->entities.view<Transform, render_object_component, render_skeleton_component>().each())
	{
		if(!resource_id_handle(r_skel.skeleton))
			continue;

		auto* skeleton = (skeleton_resource*)resource_manager_get(r_skel.skeleton, RESOURCE_TYPE_SKELETON);
		assert(skeleton->bone_count < 64);
		
		for(u32 i = 0; i < skeleton->bone_count; i++)
			tmp_bone_ls[i] = skeleton->bone_transforms[i];

		auto* anim_c = world->entities.try_get<animation_component>(entity);
		if(!anim_c)
			anim_c = world->entities.try_get<animation_component>(world->entities.get<entity_relationship>(entity).parent);

		if(anim_c && resource_id_handle(anim_c->animation))
		{
			auto* anim = (animation_resource*)resource_manager_get(anim_c->animation, RESOURCE_TYPE_ANIMATION);
			
			for(auto& channel : anim->channels)
			{
				for(u32 i = 0u; i + 1 < channel.timestamps.len; i++)
				{
					if((anim_c->cur_time >= channel.timestamps.data[i]) && (anim_c->cur_time <= channel.timestamps.data[i + 1]))
					{
						f32 a = (anim_c->cur_time - channel.timestamps.data[i]) / (channel.timestamps.data[i + 1] / channel.timestamps.data[i]);
						switch(channel.path)
						{
						case ANIM_PATH_TRANSLATION:
							tmp_bone_ls[channel.bone].pos = vec3f_lerp(reinterpret_cast<Vec3f*>(channel.values.data)[i], reinterpret_cast<Vec3f*>(channel.values.data)[i + 1], a);
							break;
						case ANIM_PATH_ROTATION:
							tmp_bone_ls[channel.bone].rot = quatf_nlerp(reinterpret_cast<Quatf*>(channel.values.data)[i], reinterpret_cast<Quatf*>(channel.values.data)[i + 1], a);
							break;
						case ANIM_PATH_SCALE:
							tmp_bone_ls[channel.bone].scale = vec3f_lerp(reinterpret_cast<Vec3f*>(channel.values.data)[i], reinterpret_cast<Vec3f*>(channel.values.data)[i + 1], a);
							break;
						}
					}
				}
			}
		}

		for(u32 i = 0; i < skeleton->bone_count; i++)
		{
			if(skeleton->bone_parents[i] > 0)
				tmp_bone_ws[i] = mat4f_mul(tmp_bone_ws[skeleton->bone_parents[i] - 1], transform_to_mat4f(tmp_bone_ls[i]));
			else
				tmp_bone_ws[i] = transform_to_mat4f(tmp_bone_ls[i]);
		}

		for(u32 i = 0; i < skeleton->bone_count; i++)
			tmp_bone_ws[i] = mat4f_mul(tmp_bone_ws[i], skeleton->bone_inv_bind_matrices[i]);

		renderer_world_update_skin(r_obj.renderer_objectID, &tmp_bone_ws[0], skeleton->bone_count);
	}
}

void Editor::draw_ui()
{
	ZoneScoped;

	ui::draw_debug_tools();

	auto window_flags =
		ImGuiWindowFlags_MenuBar		|
		ImGuiWindowFlags_NoDocking		|
		ImGuiWindowFlags_NoTitleBar		|
		ImGuiWindowFlags_NoCollapse		|
		ImGuiWindowFlags_NoResize		|
		ImGuiWindowFlags_NoMove			|
		ImGuiWindowFlags_NoBringToFrontOnFocus	|
		ImGuiWindowFlags_NoNavFocus;

	const ImGuiViewport* viewport = ImGui::GetMainViewport();
	ImGui::SetNextWindowPos(viewport->WorkPos);
	ImGui::SetNextWindowSize(viewport->WorkSize);

	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));

	bool open = true;
	ImGui::Begin("Dockspace", &open, window_flags);
	ImGui::PopStyleVar(3);
	ImGuiID dockspace_id = ImGui::GetID("Dockspace");
	ImGui::DockSpace(dockspace_id, ImVec2(0.0f, 0.0f), ImGuiDockNodeFlags_None);

	menubar_draw();

	widget_draw(widget_viewport.widget);
	widget_draw(widget_scenegraph.widget);
	widget_draw(widget_inspector.widget);
	widget_draw(widget_console.widget);

	ImGui::End();
}

void Editor::menubar_draw()
{
	if(ImGui::BeginMenuBar())
	{
		if(ImGui::Button("Run"))
		{
		}

		if(ImGui::BeginMenu("Tools"))
		{
			auto tool = widget_viewport.get_tool();
			if(ImGui::MenuItem("Grab", "G", tool == ViewportTool::Translate))
				widget_viewport.set_tool(ViewportTool::Translate);
			if(ImGui::MenuItem("Rotate", "R", tool == ViewportTool::Rotate))
				widget_viewport.set_tool(ViewportTool::Rotate);
			if(ImGui::MenuItem("Scale", "S", tool == ViewportTool::Scale))
				widget_viewport.set_tool(ViewportTool::Scale);

			if(ImGui::MenuItem("Fly", "Y", tool == ViewportTool::Fly))
			{
				widget_viewport.set_tool(ViewportTool::Fly);			
			}	

			ImGui::EndMenu();
		}

		if(ImGui::BeginMenu("World"))
		{
			bool is_night = world->night;
			auto& camera = world->entities.get<camera_component>(world->main_camera);
			if(is_night && ImGui::MenuItem("Set day"))
			{
				world->set_night(false);
				camera.aperture = 8.0f;
				camera.shutter_speed = 60.0f;
			}
			else if(!is_night && ImGui::MenuItem("Set night"))
			{
				world->set_night(true);
				camera.aperture = 1.4f;
				camera.shutter_speed = 2.0f;
			}

			ImGui::EndMenu();
		}

		if(ImGui::BeginMenu("Settings"))
		{
			if(ImGui::BeginMenu("Display"))
			{
				if(ImGui::BeginMenu("Present mode"))
				{
					auto* pmode_var = cvar_get("r_present_mode");
					
					if(ImGui::MenuItem("FIFO", nullptr, pmode_var->int_v == GPU_PRESENT_MODE_FIFO))
					{
						cvar_set(pmode_var, GPU_PRESENT_MODE_FIFO);
					}

					if(ImGui::MenuItem("FIFO_RELAXED", nullptr, pmode_var->int_v == GPU_PRESENT_MODE_FIFO_RELAXED))
					{
						cvar_set(pmode_var, GPU_PRESENT_MODE_FIFO_RELAXED);
					}

					if(ImGui::MenuItem("IMMEDIATE", nullptr, pmode_var->int_v == GPU_PRESENT_MODE_IMMEDIATE))
					{
						cvar_set(pmode_var, GPU_PRESENT_MODE_IMMEDIATE);
					}

					ImGui::EndMenu();
				}

				if(ImGui::BeginMenu("Window mode"))
				{
					auto* wmode_var = cvar_get("r_fullscreen");
					if(ImGui::MenuItem("Windowed", nullptr, wmode_var->int_v == 0))
					{
						cvar_set(wmode_var, 0);
					}

					if(ImGui::MenuItem("Borderless fullscreen", nullptr, wmode_var->int_v == 1)) 
					{
						cvar_set(wmode_var, 1);
					}

					ImGui::EndMenu();
				}

				ImGui::EndMenu();
			}
			ImGui::EndMenu();
		}

		if(ImGui::BeginMenu("Debug"))
		{
			auto* vbdebug_cvar = cvar_get("r_visbuffer_debug");
			if(ImGui::MenuItem("Visbuffer", nullptr, vbdebug_cvar->int_v > 0))
			{
				cvar_set(vbdebug_cvar, vbdebug_cvar->int_v > 0 ? 0 : 1);
			}

			ImGui::EndMenu();
		}

		if(ImGui::BeginMenu("View"))
		{
			if(ImGui::MenuItem("Console", "~", widget_console.is_open()))
			{
				widget_console.set_open(!widget_console.is_open());
			}
			ImGui::EndMenu();
		}

		ImGui::EndMenuBar();
	}
}

void Editor::create_rendertarget()
{
	framebuffer_tex = gpu_create_texture
	({
		.dim = {last_vp_size, 1u},
		.format = GPU_FORMAT_BGRA8_SRGB,
		.usage = GPU_TEXTURE_SAMPLED | GPU_TEXTURE_COLOR_ATTACHMENT
	});
	framebuffer = gpu_texture_view_descriptor(framebuffer_tex, {.format = GPU_FORMAT_BGRA8_SRGB});
	gpu_set_texture_debug_name(framebuffer_tex, "editor_framebuffer");

	auto cmd = gpu_record_commands(renderer_utility_allocator());
	gpu_push_label(cmd, "editor framebuffer init");
	gpu_texture_layout_transition(cmd, framebuffer_tex, GPU_STAGE_NONE, GPU_STAGE_RASTER_COLOR_OUTPUT, GPU_TEXTURE_LAYOUT_UNDEFINED, GPU_TEXTURE_LAYOUT_GENERAL);
	gpu_pop_label(cmd);
	renderer_utility_submit(cmd);
}

void Editor::update_main_camera()
{
	ZoneScoped;

	auto& camera_transform = world->entities.get<Transform>(world->main_camera);
	auto& camera = world->entities.get<camera_component>(world->main_camera);
	auto res = renderer_get_render_resolution();

	const float near = camera.near_plane;

	const float focal_length = 1.0f / tanf(camera.vertical_fov * DEG2RAD / 2.0f);
	const float aspect_ratio = static_cast<f32>(res.w) / static_cast<f32>(res.h);
	const float x = focal_length / aspect_ratio;
	const float y = -focal_length;

	render_camera_data cam_data
	{
		.view = transform_to_view_mat4f_unscaled(camera_transform),
		// Reverse Z, infinite far plane
                .proj = {
                        x,     0.0f,  0.0f,  0.0f,
                        0.0f,     y,  0.0f,  0.0f,
                        0.0f,  0.0f,  0.0f,  near,
                        0.0f,  0.0f, -1.0f,  0.0f
                },	
		.position = camera_transform.pos,
		.znear = near,
		.zfar = camera.far_plane,
		.exposure = camera.get_exposure()
	};

	renderer_update_camera(cam_data);
	widget_viewport.update_camera(cam_data.view, cam_data.proj);
}	

void Editor::update_env()
{
	auto dlight = world->entities.get<directional_light_component>(world->env);
	renderer_update_environment
	({
		dlight.direction,
		dlight.color,
		dlight.intensity,
		world->ambient_intensity,
		world->r_envmap
	});
}

}
