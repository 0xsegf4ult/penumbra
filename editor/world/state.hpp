#pragma once

#include <world/envmap.hpp>
#include <penumbra/ecs.hpp>
#include <penumbra/renderer.h>
#include <penumbra/base.h>
#include <penumbra/transform.h>

namespace penumbra
{

using entity_name = String;

struct entity_relationship
{
	ecs::entity parent{ecs::null};
	ecs::entity first_child{ecs::null};
	ecs::entity prev_sibling{ecs::null};
	ecs::entity next_sibling{ecs::null};
};

void add_entity_as_child(ecs::registry& graph, ecs::entity parent, ecs::entity child);
void unlink_entity(ecs::registry& graph, ecs::entity entity);

struct transform_dirty_t{};
Mat4f get_entity_world_matrix(ecs::registry& graph, ecs::entity entity);

struct WorldState
{
	explicit WorldState(Arena* arena);
	~WorldState();
	ecs::entity spawn(String name);
	void set_envmap(const EnvironmentMap& envmap);
	void update_transforms();
	void update_entity_subtree(ecs::entity entity, const Mat4f& matrix_world);
	void set_night(bool state);

	Arena* arena;
	ecs::registry entities;
	ecs::entity root;
	ecs::entity selected_entity{ecs::null};
	ecs::entity main_camera;
	ecs::entity env;
	render_environment_map r_envmap;
	float ambient_intensity;
	bool night{false};
};

}
