#include <penumbra/world/manifest.h>

#include <penumbra/log.h>
#include <penumbra/vfs.h>

namespace penumbra {

namespace {

// Pointers returned in world_manifest alias the VFS mapping. Package-backed slices are owned
// by the mount, but loose files must stay mapped for the lifetime of the returned manifest.
Arena retained_manifest_arena;
Array<vfs_slice> retained_manifest_files;

void retain_manifest_file(vfs_slice file)
{
	if(!retained_manifest_files.arena) {
		arena_init(&retained_manifest_arena, "manifest_retained", 4096);
		retained_manifest_files = array_init<vfs_slice>(&retained_manifest_arena, 16);
	}

	array_push(&retained_manifest_files, file);
}

bool validate_path_ref(const char* strings, u64 string_table_size, world_path_ref ref, bool allow_empty)
{
	if(ref.length == 0)
		return allow_empty;

	if(!strings || ref.offset > string_table_size || ref.length > string_table_size - ref.offset)
		return false;

	const char* path = strings + ref.offset;
	for(u32 i = 0; i < ref.length; i++) {
		if(path[i] == '\0')
			return false;
	}

	return true;
}

}

world_manifest world_load_manifest(String path)
{
	vfs_slice file = vfs_open(path);
	if(!file.data) {
		log_error("manifest: failed to open [" STR_PRI "]", STR_FMT(path));
		return {};
	}

	auto fail = [&](const char* reason) -> world_manifest
	{
		log_error("manifest: invalid [" STR_PRI "]: %s", STR_FMT(path), reason);
		vfs_close(file);
		return {};
	};

	if(file.size < sizeof(world_manifest_header))
		return fail("file is smaller than the manifest header");

	world_manifest_header header{};
	memcpy(&header, file.data, sizeof(header));

	if(header.magic != world_manifest_magic || header.version != world_manifest_version)
		return fail("unsupported format or version");

	usize offset = sizeof(world_manifest_header);

	if(header.string_table_size > file.size - offset)
		return fail("string table is truncated");

	const char* strings = reinterpret_cast<const char*>(file.data + offset);
	const u64 string_table_size = header.string_table_size;
	offset += static_cast<usize>(string_table_size);

	const world_staticmesh_entry* meshes = nullptr;
	if(header.mesh_count) {
		const usize bytes = static_cast<usize>(header.mesh_count) * sizeof(world_staticmesh_entry);
		if(bytes / sizeof(world_staticmesh_entry) != header.mesh_count || bytes > file.size - offset)
			return fail("mesh table is truncated");

		meshes = reinterpret_cast<const world_staticmesh_entry*>(file.data + offset);
		for(u32 i = 0; i < header.mesh_count; i++) {
			if(!validate_path_ref(strings, string_table_size, meshes[i].geometry, false) ||
				!validate_path_ref(strings, string_table_size, meshes[i].material, true))
				return fail("mesh path is out of range");
		}

		offset += bytes;
	}

	const world_physics_entry* physics = nullptr;
	if(header.phys_count) {
		const usize bytes = static_cast<usize>(header.phys_count) * sizeof(world_physics_entry);
		if(bytes / sizeof(world_physics_entry) != header.phys_count || bytes > file.size - offset)
			return fail("physics table is truncated");

		physics = reinterpret_cast<const world_physics_entry*>(file.data + offset);
		for(u32 i = 0; i < header.phys_count; i++) {
			if(!validate_path_ref(strings, string_table_size, physics[i].resource, true))
				return fail("physics path is out of range");
		}

		offset += bytes;
	}

	const world_entity_entry* entities = nullptr;
	if(header.entity_count) {
		if(file.size - offset < sizeof(world_entity_entry))
			return fail("entity table is truncated");

		entities = reinterpret_cast<const world_entity_entry*>(file.data + offset);

		usize cursor = offset;
		for(u32 i = 0; i < header.entity_count; i++) {
			if(file.size - cursor < sizeof(world_entity_entry))
				return fail("entity table is truncated");

			world_entity_entry entry{};
			memcpy(&entry, file.data + cursor, sizeof(entry));
			cursor += sizeof(world_entity_entry);

			if(entry.blob_size > file.size - cursor)
				return fail("entity blob is truncated");

			cursor += entry.blob_size;
		}

		offset = cursor;
	}

	if(offset != file.size)
		return fail("file has trailing data");

	world_manifest manifest{};
	manifest.header = header;
	manifest.strings = strings;
	manifest.string_table_size = string_table_size;
	manifest.meshes = meshes;
	manifest.physics = physics;
	manifest.entities = entities;

	if(file.vfs_slot != 0)
		retain_manifest_file(file);

	log_info(
		"manifest: loaded [" STR_PRI "] (%u meshes, %u physics, %u entities)",
		STR_FMT(path),
		header.mesh_count,
		header.phys_count,
		header.entity_count);

	return manifest;
}

}
