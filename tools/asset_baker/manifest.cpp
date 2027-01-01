#include <penumbra/asset_baker/manifest.hpp>

#include <penumbra/world/manifest.h>
#include <penumbra/file.h>

namespace penumbra::asset_baker
{

namespace
{

void set_error(String* error, const char* message)
{
	if(error)
		*error = str_from_cstr(message);
}

void append_bytes(Array<u8>* out, const void* data, usize size)
{
	if(size == 0)
		return;

	u8* dst = array_push_uninit(out, size);
	memcpy(dst, data, size);
}

struct manifest_string_cache_entry
{
	String key;
	world_path_ref ref;
};

struct manifest_strings
{
	Arena* arena;
	Array<u8> bytes;
	Array<manifest_string_cache_entry> cache;
	bool overflow{false};

	void init(Arena* a)
	{
		arena = a;
		bytes = array_init<u8>(a, 128);
		cache = array_init<manifest_string_cache_entry>(a, 16);
	}

	world_path_ref add(String value)
	{
		if(value.len == 0)
			return {};

		for(usize i = 0; i < cache.len; i++)
		{
			if(cache[i].key == value)
				return cache[i].ref;
		}

		if(bytes.len > UINT32_MAX || value.len > UINT32_MAX)
		{
			overflow = true;
			return {};
		}

		const world_path_ref ref
		{
			static_cast<u32>(bytes.len),
			static_cast<u32>(value.len)
		};
		append_bytes(&bytes, value.data, value.len);
		array_push(&cache, manifest_string_cache_entry{value, ref});
		return ref;
	}
};

}

bool build_world_manifest(
	Arena* arena,
	const manifest_data& data,
	Slice<u8>* out,
	String* error)
{
	if(data.meshes.len > UINT32_MAX || data.physics.len > UINT32_MAX || data.entities.len > UINT32_MAX)
	{
		set_error(error, "manifest entry count exceeds u32 range");
		return false;
	}

	manifest_strings strings{};
	strings.init(arena);

	world_staticmesh_entry* meshes = arena_push<world_staticmesh_entry>(arena, data.meshes.len);
	for(usize i = 0; i < data.meshes.len; i++)
	{
		const auto& mesh = data.meshes[i];
		meshes[i].geometry = strings.add(mesh.geometry);
		meshes[i].material = strings.add(mesh.material);
		meshes[i].transform = mesh.transform;
	}

	world_physics_entry* physics = arena_push<world_physics_entry>(arena, data.physics.len);
	for(usize i = 0; i < data.physics.len; i++)
	{
		const auto& entry = data.physics[i];
		world_physics_entry& out_entry = physics[i];
		out_entry.shape_type = entry.shape_type;
		out_entry.resource = strings.add(entry.resource);
		out_entry.center = entry.center;
		out_entry.rotation = entry.rotation;
		out_entry.half_extent = entry.half_extent;
	}

	for(usize i = 0; i < data.entities.len; i++)
	{
		if(data.entities[i].blob.len > UINT32_MAX)
		{
			set_error(error, "manifest entity blob exceeds u32 range");
			return false;
		}
	}

	if(strings.overflow || strings.bytes.len > UINT32_MAX)
	{
		set_error(error, "manifest string table is too large");
		return false;
	}

	world_manifest_header header{};
	header.magic = world_manifest_magic;
	header.version = world_manifest_version;
	header.mesh_count = static_cast<u32>(data.meshes.len);
	header.phys_count = static_cast<u32>(data.physics.len);
	header.entity_count = static_cast<u32>(data.entities.len);
	header.string_table_size = static_cast<u32>(strings.bytes.len);

	Array<u8> bytes = array_init<u8>(arena, 256);
	append_bytes(&bytes, &header, sizeof(header));
	append_bytes(&bytes, strings.bytes.data, strings.bytes.len);
	append_bytes(&bytes, meshes, data.meshes.len * sizeof(world_staticmesh_entry));
	append_bytes(&bytes, physics, data.physics.len * sizeof(world_physics_entry));

	for(usize i = 0; i < data.entities.len; i++)
	{
		const auto& entity = data.entities[i];
		world_entity_entry entry{};
		entry.class_id = entity.class_id;
		entry.blob_size = static_cast<u32>(entity.blob.len);
		entry.transform = entity.transform;
		append_bytes(&bytes, &entry, sizeof(entry));
		append_bytes(&bytes, entity.blob.data, entity.blob.len);
	}

	if(out)
		*out = {bytes.data, bytes.len};
	return true;
}

bool write_world_manifest(
	Arena* arena,
	String path,
	const manifest_data& data,
	String* error)
{
	Slice<u8> bytes{};
	if(!build_world_manifest(arena, data, &bytes, error))
		return false;

	return file_write_all(path, bytes, error);
}

}
