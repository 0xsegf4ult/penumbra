#pragma once

#include <penumbra/base.h>
#include <penumbra/math.h>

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
	Mat4f transform{mat4f_identity()};
};

enum manifest_shape_type : u32
{
	MANIFEST_SHAPE_NONE,
	MANIFEST_SHAPE_SPHERE,
	MANIFEST_SHAPE_CAPSULE,
	MANIFEST_SHAPE_BOX,
	MANIFEST_SHAPE_BLOB
};

struct manifest_physics_entry
{
	u32 shape_type{0};
	std::string resource;
	Vec3f center{0.0f, 0.0f, 0.0f};
	Quatf rotation{quatf_identity()};
	Vec3f half_extent{0.0f, 0.0f, 0.0f};
};

struct manifest_entity_entry
{
	u32 class_id{0};
	Mat4f transform{mat4f_identity()};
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
