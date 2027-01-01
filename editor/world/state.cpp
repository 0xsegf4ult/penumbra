#include <world/state.hpp>
#include <world/envmap.hpp>
#include <world/components/camera.hpp>
#include <world/components/render.hpp>
#include <world/components/terrain.hpp>
#include <world/components/lights.hpp>
#include <penumbra/ecs.hpp>
#include <penumbra/renderer.h>
#include <penumbra/resource.h>
#include <penumbra/renderer_material.h>
#include <penumbra/base.h>
#include <penumbra/transform.h>
#include <tracy/Tracy.hpp>

namespace penumbra
{

static EnvironmentMap env_day;
static EnvironmentMap env_night;

void add_entity_as_child(ecs::registry& graph, ecs::entity parent, ecs::entity child)
{
	entity_relationship& re = graph.get<entity_relationship>(parent);
	if(!graph.valid(re.first_child))
	{
		re.first_child = child;
	}
	else
	{
		ecs::entity cur = re.first_child;
		for(;;)
		{
			const auto& er = graph.get<entity_relationship>(cur);
			if(graph.valid(er.next_sibling))
				cur = er.next_sibling;
			else
				break;
		}

		graph.get<entity_relationship>(cur).next_sibling = child;
		graph.get<entity_relationship>(child).prev_sibling = cur;
	}

	graph.get<entity_relationship>(child).parent = parent;
}

void unlink_entity(ecs::registry& graph, ecs::entity entity)
{
	entity_relationship& re = graph.get<entity_relationship>(entity);
	if(graph.valid(re.prev_sibling))
	{
		graph.get<entity_relationship>(re.prev_sibling).next_sibling = re.next_sibling;
		return;
	}

	if(graph.valid(re.parent))
	{
		auto& p_re = graph.get<entity_relationship>(re.parent);
		if(p_re.first_child == entity)
			p_re.first_child = re.next_sibling;			
	}
}

Mat4f get_entity_world_matrix(ecs::registry& graph, ecs::entity entity)
{
	ZoneScoped;

	entity_relationship& re = graph.get<entity_relationship>(entity);
	Transform& tx = graph.get<Transform>(entity);
	if(graph.valid(re.parent))
		return mat4f_mul(get_entity_world_matrix(graph, re.parent), transform_to_mat4f(tx));
	else
		return transform_to_mat4f(tx);
}

WorldState::WorldState(Arena* arena) : arena{arena}
{
	root = spawn("root");

	main_camera = spawn("main_camera");
	add_entity_as_child(entities, root, main_camera);
	entities.emplace<camera_component>(main_camera);

	env = spawn("env");
	add_entity_as_child(entities, root, env);
	entities.emplace<directional_light_component>(env, Vec3f{-0.14f, -0.3f, -0.3f}, Vec3f{0.68f, 0.53f, 0.46f}, 38000.0f);

	env_day = load_envmap(arena, "common://kloppenheim");
	//env_night = load_envmap(arena, "hdri/kloppenheim_night");
	set_night(false);
}

WorldState::~WorldState()
{
}

ecs::entity WorldState::spawn(String name)
{
	auto ent = entities.create();
	entities.emplace<entity_name>(ent, str_push_copy(arena, name));
	entities.emplace<entity_relationship>(ent);
	entities.emplace<Transform>(ent);
	return ent;
}

void WorldState::set_envmap(const EnvironmentMap& envmap)
{
	r_envmap.sky = ((texture_resource*)resource_manager_get(envmap.sky, RESOURCE_TYPE_TEXTURE))->descriptor;
	r_envmap.irradiance = ((texture_resource*)resource_manager_get(envmap.irradiance, RESOURCE_TYPE_TEXTURE))->descriptor;
	r_envmap.prefiltered = ((texture_resource*)resource_manager_get(envmap.prefiltered, RESOURCE_TYPE_TEXTURE))->descriptor;
}

void WorldState::set_night(bool state)
{
	if(state)
	{
		set_envmap(env_night);
		entities.get<directional_light_component>(env).color = Vec3f{0.53f, 0.57f, 0.78f};
		entities.get<directional_light_component>(env).intensity = 1.0f;
		ambient_intensity = 1.0f;
	}
	else
	{
		set_envmap(env_day);
		entities.get<directional_light_component>(env).color = Vec3f{0.68f, 0.53f, 0.46f};
		entities.get<directional_light_component>(env).intensity = 48000.0f;
		ambient_intensity = 1200.0f;
	}

	night = state;
}

void WorldState::update_transforms()
{
	ZoneScoped;

	for(auto [entity] : entities.view<transform_dirty_t>().each())
	{
		auto wm = get_entity_world_matrix(entities, entity);
		update_entity_subtree(entity, wm);
		entities.remove<transform_dirty_t>(entity);
	}
}

void WorldState::update_entity_subtree(ecs::entity entity, const Mat4f& matrix_world)
{
	auto* robj = entities.try_get<render_object_component>(entity);
	if(robj)
	{
		renderer_world_update_object(robj->renderer_objectID, matrix_world);
	}

	if(auto* terr = entities.try_get<terrain_component>(entity))
	{
		for(usize i = 0; i < terr->tiles.len; i++)
			renderer_world_update_object(terr->tiles.data[i], mat4f_mul(matrix_world, terr->tile_local.data[i]));
	}

	entity_relationship& re = entities.get<entity_relationship>(entity);
	ecs::entity child = re.first_child;
	while(entities.valid(child))
	{
		update_entity_subtree(child, mat4f_mul(matrix_world, transform_to_mat4f(entities.get<Transform>(child))));
		child = entities.get<entity_relationship>(child).next_sibling;
	}
}

}
