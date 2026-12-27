#pragma once

#include <penumbra/math/matrix.hpp>
#include <penumbra/math/quaternion.hpp>
#include <penumbra/math/vector.hpp>
#include <penumbra/types.hpp>

#include <filesystem>
#include <string>
#include <vector>

namespace penumbra::asset_baker
{

// Generic on-disk world manifest data. Clients are responsible for what entity class ids,
// physics shapes and property blobs mean; the baker only serializes the engine container.
struct manifest_mesh_entry
{
	std::string geometry;
	std::string material;
	mat4 transform{mat4::identity()};
};

struct manifest_physics_entry
{
	u32 shape_type{0};
	std::string resource;
	vec3 center{};
	Quaternion rotation{Quaternion::identity()};
	vec3 half_extent{};
};

struct manifest_entity_entry
{
	u32 class_id{0};
	mat4 transform{mat4::identity()};
	std::vector<u8> blob;
};

struct manifest_data
{
	std::vector<manifest_mesh_entry> meshes;
	std::vector<manifest_physics_entry> physics;
	std::vector<manifest_entity_entry> entities;
};

bool build_world_manifest(
	const manifest_data& data,
	std::vector<u8>& out,
	std::string& error);

bool write_world_manifest(
	const std::filesystem::path& path,
	const manifest_data& data,
	std::string& error);

}
