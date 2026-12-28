#pragma once

#include <penumbra/base.h>
#include <penumbra/math.h>
#include <penumbra/vfs.hpp>

#include <string_view>

namespace penumbra 
{

constexpr u32 world_manifest_magic = 0x42465050u;
constexpr u32 world_manifest_version = 3u;

struct world_path_ref
{
	u32 offset;
	u32 length;
};

static_assert(sizeof(world_path_ref) == 8, "world_path_ref layout changed");

struct world_manifest_header 
{
	u32 magic;      // world_manifest_magic
	u32 version;    // world_manifest_version
	u32 mesh_count;
	u32 phys_count;
	u32 entity_count;
	u32 string_table_size;
	u32 padding[2];
};

static_assert(sizeof(world_manifest_header) == 32, "world_manifest_header layout changed");

struct world_staticmesh_entry 
{
	world_path_ref geometry;
	world_path_ref material;
	Mat4f transform;
};

static_assert(sizeof(world_staticmesh_entry) == 80, "world_staticmesh_entry layout changed");

enum manifest_physics_shape_type : u32
{
	MANIFEST_SHAPE_NONE,
	MANIFEST_SHAPE_BOX,
	MANIFEST_SHAPE_SPHERE,
	MANIFEST_SHAPE_CAPSULE,
	MANIFEST_SHAPE_BLOB
};

struct world_physics_entry 
{
	u32 shape_type;
	u32 padding;
	world_path_ref resource; // Used for Hull/Mesh shapes
	Vec3f center;
	Quatf rotation;
	Vec3f half_extent; // Or radius/height
};

static_assert(sizeof(world_physics_entry) == 56, "world_physics_entry layout changed");

struct world_entity_entry 
{
	u32 class_id;
	u32 blob_size;      // Size of custom logic data
	Mat4f transform;
	// Property blob follows immediately after this struct in the binary file
};

struct world_manifest 
{
	world_manifest_header header;
	const char* strings;
	u64 string_table_size;
	const world_staticmesh_entry* meshes;
	const world_physics_entry* physics;
	const world_entity_entry* entities;
};

inline std::string_view world_manifest_path(const world_manifest& manifest, world_path_ref ref)
{
	if(ref.length == 0 || !manifest.strings || ref.offset > manifest.string_table_size ||
		ref.length > manifest.string_table_size - ref.offset)
		return {};

	return {manifest.strings + ref.offset, ref.length};
}

world_manifest world_load_manifest(const vfs_path& path);

}
