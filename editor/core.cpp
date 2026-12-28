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

#include <penumbra/cvar.hpp>
#include <penumbra/gpu.hpp>
#include <penumbra/log.h>
#include <penumbra/math.h>
#include <penumbra/transform.h>
#include <penumbra/physics.hpp>
#include <penumbra/renderer.hpp>
#include <penumbra/resource.hpp>
#include <penumbra/window.hpp>
#include <penumbra/ui.hpp>
#include <penumbra/anim.hpp>
#include <penumbra/world/manifest.hpp>

#include <tracy/Tracy.hpp>

#include <filesystem>
#include <format>
#include <memory>

namespace penumbra
{

namespace
{

vfs_path resolve_manifest_input(const vfs_path& input)
{
	const std::string raw = input.string();
	const auto scheme_pos = raw.find("://");
	if(scheme_pos != std::string::npos)
	{
		const std::string package = raw.substr(0, scheme_pos);
		if(!package.empty())
		{
			std::error_code ec;
			const vfs_path pkg = vfs_path{package + ".pkg"};
			if(std::filesystem::is_regular_file(pkg, ec))
				vfs_mount(pkg);
		}
		return input;
	}

	std::error_code ec;
	if(input.extension() == ".pkg")
	{
		vfs_mount(input);
		return vfs_path{input.stem().string() + "://world.manifest"};
	}

	// Accept a bare package stem such as "qmv2_arena" as well as a .pkg path.
	vfs_path package = input;
	package += ".pkg";
	if(std::filesystem::is_regular_file(package, ec))
	{
		vfs_mount(package);
		return vfs_path{input.stem().string() + "://world.manifest"};
	}

	if(std::filesystem::is_directory(input, ec))
	{
		const vfs_path manifest = input / "world.manifest";
		if(std::filesystem::is_regular_file(manifest, ec))
			return manifest;
	}

	return input;
}

u32 load_manifest_meshes(WorldState& world, const world_manifest& manifest, const vfs_path& manifest_path)
{
	u32 loaded = 0;

	for(u32 i = 0; i < manifest.header.mesh_count; i++)
	{
		const world_staticmesh_entry& entry = manifest.meshes[i];

		const std::string_view geometry_ref = world_manifest_path(manifest, entry.geometry);
		if(geometry_ref.empty())
		{
			log_error("editor: manifest mesh %u has an empty geometry path", i);
			continue;
		}

		const vfs_path geometry_path = vfs_resolve_relative(manifest_path, geometry_ref);
		const ResourceID geometry_id = resource_manager_load(geometry_path);
		if(!resource_manager_get(geometry_id, RESOURCE_TYPE_GEOMETRY))
		{
			log_error("editor: failed to load manifest mesh %u geometry [%s]", i, geometry_ref);
			continue;
		}

		ResourceID material_id{};
		const std::string_view material_ref = world_manifest_path(manifest, entry.material);
		if(!material_ref.empty())
		{
			const vfs_path material_path = vfs_resolve_relative(manifest_path, material_ref);
			material_id = resource_manager_load(material_path);
			if(!resource_manager_get(material_id, RESOURCE_TYPE_MATERIAL))
			{
				log_warn("editor: failed to load manifest mesh %u material [%s]", i, material_ref);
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
		const ecs::entity entity = world.spawn(std::format("mesh_{}", i));
		world.entities.get<Transform>(entity) = Transform{translation, rotation, scale};
		add_entity_as_child(world.entities, world.root, entity);
		world.entities.emplace<render_object_component>(entity, geometry_id, material_id, renderer_id);*/
		loaded++;
	}

	return loaded;
}

}

Editor::Editor(window_t wnd, WorldState* ws, int argc, const char** argv) : window{wnd}, world{ws}
{
	imgui_add_hook([this](){draw_ui();});

	create_rendertarget();
	widgets.push_back(std::make_unique<Viewport>(&framebuffer, world));
	widget_viewport = reinterpret_cast<Viewport*>(widgets.back().get());

	widgets.push_back(std::make_unique<ScenegraphView>(world));
	widgets.push_back(std::make_unique<Inspector>(world));
	widgets.push_back(std::make_unique<ConsoleWidget>());
	console = reinterpret_cast<ConsoleWidget*>(widgets.back().get());	

	vfs_path def_prefab = "bistrov2";
	if(argc >= 2)
		def_prefab = argv[1];

	const vfs_path manifest_path = resolve_manifest_input(def_prefab);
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

	auto vp_size = widget_viewport->get_size();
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

	widget_viewport->update_render_target(&framebuffer);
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
				for(u32 i = 0u; i < channel.timestamps.size() - 1; i++)
				{
					if((anim_c->cur_time >= channel.timestamps[i]) && (anim_c->cur_time <= channel.timestamps[i + 1]))
					{
						f32 a = (anim_c->cur_time - channel.timestamps[i]) / (channel.timestamps[i + 1] / channel.timestamps[i]);
						switch(channel.path)
						{
						case ANIM_PATH_TRANSLATION:
							tmp_bone_ls[channel.bone].pos = vec3f_lerp(reinterpret_cast<Vec3f*>(channel.values.data())[i], reinterpret_cast<Vec3f*>(channel.values.data())[i + 1], a);
							break;
						case ANIM_PATH_ROTATION:
							tmp_bone_ls[channel.bone].rot = quatf_nlerp(reinterpret_cast<Quatf*>(channel.values.data())[i], reinterpret_cast<Quatf*>(channel.values.data())[i + 1], a);
							break;
						case ANIM_PATH_SCALE:
							tmp_bone_ls[channel.bone].scale = vec3f_lerp(reinterpret_cast<Vec3f*>(channel.values.data())[i], reinterpret_cast<Vec3f*>(channel.values.data())[i + 1], a);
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

	for(auto& widget : widgets)
		widget->draw();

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
			auto tool = widget_viewport->get_tool();
			if(ImGui::MenuItem("Grab", "G", tool == ViewportTool::Translate))
				widget_viewport->set_tool(ViewportTool::Translate);
			if(ImGui::MenuItem("Rotate", "R", tool == ViewportTool::Rotate))
				widget_viewport->set_tool(ViewportTool::Rotate);
			if(ImGui::MenuItem("Scale", "S", tool == ViewportTool::Scale))
				widget_viewport->set_tool(ViewportTool::Scale);

			if(ImGui::MenuItem("Fly", "Y", tool == ViewportTool::Fly))
			{
				widget_viewport->set_tool(ViewportTool::Fly);			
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
			if(ImGui::MenuItem("Console", "~", console->is_open()))
			{
				console->set_open(!console->is_open());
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

	const float focal_length = 1.0f / std::tan(camera.vertical_fov * DEG2RAD / 2.0f);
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
	widget_viewport->update_camera(cam_data.view, cam_data.proj);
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
