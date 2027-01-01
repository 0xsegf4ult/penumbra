#include <widgets/inspector.hpp>
#include <world/state.hpp>
#include <world/components/animation.hpp>
#include <world/components/camera.hpp>
#include <world/components/lights.hpp>
#include <world/components/render.hpp>
#include <world/components/physics.hpp>

#include <penumbra/transform.h>
#include <penumbra/anim.hpp>
#include <penumbra/ecs.hpp>
#include <penumbra/physics.h>
#include <penumbra/renderer_material.h>
#include <penumbra/ui.h>
#include <penumbra/base.h>

namespace penumbra
{

static bool inspect_float(const char* title, f32& flt, Vec2f range = Vec2f{0.0f, 0.0f})
{
	ImGui::PushID(title);

	ImGui::Columns(2);
	ImGui::SetColumnWidth(0, 100);
	ImGui::Text("%s", title);

	ImGui::NextColumn();
	ImGui::SetNextItemWidth(-1.0f);

	bool dirty = false;
	if(ImGui::DragFloat("##float", &flt, 0.1f, range.x, range.y, "%.2f"))
		dirty = true;

	ImGui::Columns(1);
	ImGui::PopID();
	return dirty;
}

static bool inspect_vec3(const char* title, Vec3f& vector, bool is_unit = false)
{
	ImGui::PushID(title);

	ImGui::Columns(2);
	ImGui::SetColumnWidth(0, 100);
	ImGui::Text("%s", title);

	ImGui::NextColumn();
	ImGui::SetNextItemWidth(-1.0f);

	bool dirty = false;
	if(ImGui::DragFloat3("##vec3", &vector.x, 0.1f, is_unit ? -1.0f : 0.0f, is_unit ? 1.0f : 0.0f, "%.2f"))
		dirty = true;

	ImGui::Columns(1);
	ImGui::PopID();
	return dirty;
}

static bool inspect_quat(const char* title, Quatf& quat)
{
	ImGui::PushID(title);

	ImGui::Columns(2);
	ImGui::SetColumnWidth(0, 100);
	ImGui::Text("%s", title);

	ImGui::NextColumn();
	ImGui::SetNextItemWidth(-1.0f);

	bool dirty = false;
	if(ImGui::DragFloat4("##quat", &quat.x, 0.1f, -1.0f, 1.0f, "%.2f"))
		dirty = true;

	ImGui::Columns(1);
	ImGui::PopID();
	return dirty;
}

static bool inspect_transform(Transform& transform)
{
	ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_DefaultOpen;

	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2{ 4, 4 });
	bool dirty = false;
	if(ImGui::CollapsingHeader("Transform", flags))
	{
		dirty |= inspect_vec3("Translation", transform.pos);
		dirty |= inspect_quat("Rotation", transform.rot);
		dirty |= inspect_vec3("Scale", transform.scale);
	}
	ImGui::PopStyleVar();

	return dirty;
}

static void inspect_camera(camera_component& camera)
{
	if(ImGui::CollapsingHeader("Camera"))
	{
		ImGui::DragFloat("Aperture", &camera.aperture, 1.0f, 1.0f, 48.0f, "f/%.1f");
		ImGui::DragFloat("Shutter speed", &camera.shutter_speed, 1.0f, 1.0f, 4000.0f, "1/%.fs");
		ImGui::DragFloat("ISO", &camera.iso, 1.0f, 100.0f, 1600.0f);
		ImGui::DragFloat("Exposure compensation", &camera.exposure_compensation, 0.0f, -16.0f, 16.0f, "%.fEV");

		ImGui::Combo("Projection", reinterpret_cast<int*>(&camera.projection), "Perspective\0Orthographic\0\0");
		ImGui::DragFloat("Vertical FOV", &camera.vertical_fov, 0.1f, 45.0f, 120.0f);
		ImGui::DragFloat("Near plane", &camera.near_plane, 0.01f, 0.01f, 1.0f);
		ImGui::DragFloat("Far plane", &camera.far_plane, 0.1f);
	}
}

static void inspect_directional_light(directional_light_component& light)
{
	if(ImGui::CollapsingHeader("Directional light"))
	{
		ImGui::DragFloat3("Direction", &light.direction.x, 0.01f, -1.0f, 1.0f);
		ImGui::ColorEdit3("Color", &light.color.x);
		ImGui::DragFloat("Intensity", &light.intensity, 0.1f, 0.0f, 0.0f, "%.0flx");
	}
}

static bool inspect_point_light(point_light_component& light)
{
	bool dirty = false;
	if(ImGui::CollapsingHeader("Point light"))
	{
		dirty |= ImGui::ColorEdit3("Color", &light.color.x);
		dirty |= ImGui::DragFloat("Intensity", &light.intensity, 0.1f, 0.0f, 0.0f, "%.0flm");
		dirty |= ImGui::DragFloat("Radius", &light.radius, 0.1f, 0.0f, 0.0f);
		dirty |= ImGui::Checkbox("Casts shadows", &light.shadowcast);
	}
	return dirty;
}

static bool inspect_spot_light(spotlight_component& light)
{
	bool dirty = false;
	if(ImGui::CollapsingHeader("Spotlight"))
	{
		dirty |= ImGui::DragFloat3("Direction", &light.direction.x, 0.01f, -1.0f, 1.0f);
		dirty |= ImGui::ColorEdit3("Color", &light.color.x);
		dirty |= ImGui::DragFloat("Intensity", &light.intensity, 0.1f, 0.0f, 0.0f, "%.0flm");
		dirty |= ImGui::DragFloat("Range", &light.range, 0.1f, 0.0f, 0.0f);
		dirty |= ImGui::DragFloat("Inner cone", &light.inner_cone, 0.1f, 0.0f, light.outer_cone);
		dirty |= ImGui::DragFloat("Outer cone", &light.outer_cone, 0.1f, light.inner_cone, 180.0f);
		dirty |= ImGui::Checkbox("Casts shadows", &light.shadowcast);
	}
	return dirty;
}
	
static void inspect_material(const ResourceID& rid)
{
	auto* mtl = (material_resource*)resource_manager_get(rid, RESOURCE_TYPE_MATERIAL);

	if(ImGui::CollapsingHeader("Material"))
	{
		bool dirty = false;
		
		//FIXME: material asset stores no name
		ImGui::Text("%s", "material_pbr"); 

		dirty |= ImGui::ColorEdit4("Color factor", &mtl->factors.albedo.x);
		dirty |= ImGui::DragFloat("Roughness factor", &mtl->factors.roughness, 0.01f, 0.0f, 1.0f);
		dirty |= ImGui::DragFloat("Metallic factor", &mtl->factors.metallic, 0.01f, 0.0f, 1.0f);
		dirty |= ImGui::DragFloat("Normal factor", &mtl->factors.normal, 0.01f, 0.0f, 1.0f);
		dirty |= ImGui::DragFloat("Reflectivity", &mtl->factors.reflectivity, 0.01f, 0.0f, 1.0f);
		dirty |= ImGui::ColorEdit3("Emissive color", &mtl->factors.emissive.x);

		bool has_alpha_cutoff = false;

		if(mtl->flags & MATERIAL_ALPHA_MASK)
		{
			has_alpha_cutoff = true;
			ImGui::Text("MATERIAL_FLAG_ALPHA_MASK");
		}
		else if(mtl->flags & MATERIAL_ALPHA_BLEND)
		{
			ImGui::Text("MATERIAL_FLAG_ALPHA_BLEND");
		}

		if(has_alpha_cutoff)
		{
			dirty |= ImGui::DragFloat("Alpha threshold", &mtl->factors.alpha_cf, 0.01f, 0.0f, 1.0f);
		}

		if(mtl->flags & MATERIAL_CLEARCOAT)
		{
			dirty |= ImGui::DragFloat("Clearcoat factor", &mtl->clearcoat.factor, 0.01f, 0.0f, 1.0f);
			dirty |= ImGui::DragFloat("Clearcoat roughness factor", &mtl->clearcoat.roughness_factor, 0.01f, 0.0f, 1.0f);
		}

//		if(dirty)
			//resource_manager_sync_material(rid);
	}
}

static void inspect_animation(Arena* arena, animation_component& anim)
{
	if(ImGui::CollapsingHeader("Animation"))
	{
		char anim_name[256];
		anim_name[0] = '\0';

		if(resource_id_handle(anim.animation))
		{
			auto* res = (animation_resource*)resource_manager_get(anim.animation, RESOURCE_TYPE_ANIMATION);
			const usize copy_len = res->name.len < sizeof(anim_name) - 1 ? res->name.len : sizeof(anim_name) - 1;
			if(copy_len)
				memcpy(anim_name, res->name.data, copy_len);
			anim_name[copy_len] = '\0';
		}
		else
		{
			memcpy(anim_name, "none", 5);
		}

		ImGui::InputText("Animation##name", anim_name, sizeof(anim_name));
		if(ImGui::BeginDragDropTarget())
		{
			if(const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("resource_payload"))
			{
				ResourceID rid = *reinterpret_cast<ResourceID*>(payload->Data);
				if(resource_id_type(rid) == RESOURCE_TYPE_ANIMATION && resource_id_handle(rid))
				{
					anim.animation = rid;
				}
			}
			ImGui::EndDragDropTarget();
		}
		
		if(ImGui::IsItemDeactivatedAfterEdit())
		{
			anim.animation = resource_manager_load(str_pushf(arena, "anim/%s", anim_name));
		}
		
		if(resource_id_handle(anim.animation))
		{
			auto* res = (animation_resource*)resource_manager_get(anim.animation, RESOURCE_TYPE_ANIMATION);
			ImGui::SliderFloat("Time", &anim.cur_time, res->start_time, res->end_time, "%.3fs");
		
			if(ImGui::Button(anim.running ? "Stop" : "Start"))
				anim.running = !anim.running;
			
			ImGui::SameLine();

			ImGui::Checkbox("Loop", &anim.loop);
		}
	}
}
	
static void inspect_rigidbody(rigidbody_component& rb)
{
	if(ImGui::CollapsingHeader("Rigidbody"))
	{
		int bt = rb.desc.type;
		int mt = rb.desc.motion;

		ImGui::Combo("Body type", &bt, "Static\0Kinematic\0Dynamic\0\0");
		ImGui::Combo("Motion type", &mt, "Discrete\0CCD\0\0");

		rb.desc.type = physicsBodyType{u8(bt)};
		rb.desc.motion = physicsMotionType{u8(mt)};
	}
}

static void inspect_sphere_collider(sphere_collider_component& scol)
{
	if(ImGui::CollapsingHeader("Sphere collider"))
	{
		inspect_float("Radius", scol.desc.radius);
	}
}

static void inspect_capsule_collider(capsule_collider_component& ccol)
{
	if(ImGui::CollapsingHeader("Capsule collider"))
	{
		inspect_vec3("Hemisphere 1", ccol.desc.center1);
		inspect_vec3("Hemisphere 2", ccol.desc.center2);
		inspect_float("Radius", ccol.desc.radius);
	}
}

static void inspect_box_collider(box_collider_component& bcol)
{
	if(ImGui::CollapsingHeader("Box collider"))
	{
		inspect_vec3("Edges", bcol.half_size);
	}
}	

static void inspector_on_draw(Widget* widget, void* userdata)
{
	(void)widget;
	static_cast<Inspector*>(userdata)->on_draw();
}

Inspector::Inspector(WorldState* ws) : world{ws}
{
	widget_init(widget, "Inspector", 0, nullptr, inspector_on_draw, this);
}

void Inspector::on_draw()
{
	if(!world)
		return;

	auto& graph = world->entities;
	if(!graph.valid(world->selected_entity))
		return;

	auto& name = graph.get<entity_name>(world->selected_entity);
	ImGuiInputTextFlags tflags = ImGuiInputTextFlags_EnterReturnsTrue;

	char name_buf[256];
	const usize name_len = name.len < sizeof(name_buf) - 1 ? name.len : sizeof(name_buf) - 1;
	if(name_len)
		memcpy(name_buf, name.data, name_len);
	name_buf[name_len] = '\0';

	if(ImGui::InputText("##ent_name", name_buf, sizeof(name_buf), tflags))
		name = str_push_copy(world->arena, str_from_cstr(name_buf));
	ImGui::SameLine();
	
	auto& transform = graph.get<Transform>(world->selected_entity);
	auto* camera = graph.try_get<camera_component>(world->selected_entity);
	auto* robj = graph.try_get<render_object_component>(world->selected_entity);
	auto* dlight = graph.try_get<directional_light_component>(world->selected_entity);
	auto* pl = graph.try_get<point_light_component>(world->selected_entity);
	auto* sl = graph.try_get<spotlight_component>(world->selected_entity);
	auto* anim = graph.try_get<animation_component>(world->selected_entity);
//		auto* emitter = graph.try_get<emitter_component>(world->selected_entity);
	auto* rb = graph.try_get<rigidbody_component>(world->selected_entity);
	auto* scol = graph.try_get<sphere_collider_component>(world->selected_entity);
	auto* ccol = graph.try_get<capsule_collider_component>(world->selected_entity);
	auto* bcol = graph.try_get<box_collider_component>(world->selected_entity);

	bool has_collider = scol || ccol || bcol;

	if(ImGui::Button("Add component"))
		ImGui::OpenPopup("component_add");

	if(ImGui::BeginPopupContextItem("component_add"))
	{
		if(!pl && ImGui::Selectable("Point light"))
		{
			pl = &graph.emplace<point_light_component>(world->selected_entity);
			/*pl->offset = renderer_write_point_light(RenderLightData
			{
				vec4{transform.translation, 0.0f},
				vec4{pl->color * pl->intensity, pl->radius},
				vec4{0.0f}
			});*/
		}

		if(!sl && ImGui::Selectable("Spotlight"))
		{
			sl = &graph.emplace<spotlight_component>(world->selected_entity);
			/*sl->offset = renderer_write_spot_light(RenderLightData
			{
				vec4{transform.translation, sl->inner_cone},
				vec4{sl->color * sl->intensity, sl->range},
				vec4{sl->direction, sl->outer_cone}
			});*/
		}

		if(!anim && ImGui::Selectable("Animation"))
		{
			anim = &graph.emplace<animation_component>(world->selected_entity, ResourceID{});
		}
/*
		if(!emitter && ImGui::Selectable("Emitter"))
		{
			emitter = &graph.emplace<emitter_component>(world->selected_entity, renderer_create_particlesystem(1024));
		}	
*/
		if(!rb && ImGui::Selectable("Rigidbody"))
		{
			auto body = physics_create_body({});
			rb = &graph.emplace<rigidbody_component>(world->selected_entity, physicsBodyDesc{}, body);
		}
		
		if(!has_collider && ImGui::Selectable("Sphere collider"))
		{
			scol = &graph.emplace<sphere_collider_component>(world->selected_entity, physicsSphere{vec3f_zero(), 1.0f});
		}

		if(!has_collider && ImGui::Selectable("Capsule collider"))
		{
			ccol = &graph.emplace<capsule_collider_component>(world->selected_entity, physicsCapsule{Vec3f{0.0f, 0.25f, 0.0f}, Vec3f{0.0f, -0.25f, 0.0f}, 0.5f});
		}

		if(!has_collider && ImGui::Selectable("Box collider"))
		{
			bcol = &graph.emplace<box_collider_component>(world->selected_entity, Vec3f{0.5f, 0.5f, 0.5f});
		}



		ImGui::EndPopup();
	}

	auto transform_dirty = inspect_transform(transform);
	if(transform_dirty)
		graph.emplace<transform_dirty_t>(world->selected_entity);

	if(camera)
		inspect_camera(*camera);
	
	if(robj)
	{
		if(resource_id_handle(robj->material))
			inspect_material(robj->material);
	}
	
	if(dlight)
		inspect_directional_light(*dlight);

	if(pl)
	{
		auto dirty = inspect_point_light(*pl);
		if(dirty)
		{
			/*renderer_write_point_light(pl->offset, RenderLightData
			{
				vec4{transform.translation, 0.0f},
				vec4{pl->color * pl->intensity, pl->radius},
				vec4{0.0f}
			});*/
		}
	}

	if(sl)
	{
		auto dirty = inspect_spot_light(*sl);
		if(dirty)
		{
			/*renderer_write_spot_light(sl->offset, RenderLightData
			{
				vec4{transform.translation, sl->inner_cone},
				vec4{sl->color * sl->intensity, sl->range},
				vec4{sl->direction, sl->outer_cone}
			});*/
		}
	}

	if(anim)
		inspect_animation(world->arena, *anim);
	
	if(rb)
		inspect_rigidbody(*rb);

	if(scol)
		inspect_sphere_collider(*scol);

	if(ccol)
		inspect_capsule_collider(*ccol);

	if(bcol)
		inspect_box_collider(*bcol);
}

}
