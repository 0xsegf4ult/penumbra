#include <penumbra/asset_baker/manifest.hpp>

#include <penumbra/world/manifest.hpp>

#include <cstdint>
#include <format>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace penumbra::asset_baker
{

namespace
{

void append_bytes(std::vector<u8>& out, const void* data, size_t size)
{
	if(size == 0)
		return;

	const auto* bytes = static_cast<const u8*>(data);
	out.insert(out.end(), bytes, bytes + size);
}

struct manifest_strings
{
	std::vector<u8> bytes;
	std::unordered_map<std::string, world_path_ref> cache;
	bool overflow{false};

	world_path_ref add(std::string_view value)
	{
		if(value.empty())
			return {};

		std::string key{value};
		if(auto it = cache.find(key); it != cache.end())
			return it->second;

		if(bytes.size() > UINT32_MAX || value.size() > UINT32_MAX)
		{
			overflow = true;
			return {};
		}

		const world_path_ref ref
		{
			static_cast<u32>(bytes.size()),
			static_cast<u32>(value.size())
		};
		append_bytes(bytes, value.data(), value.size());
		cache.emplace(std::move(key), ref);
		return ref;
	}
};

}

bool build_world_manifest(const manifest_data& data, std::vector<u8>& out, std::string& error)
{
	if(data.meshes.size() > UINT32_MAX || data.physics.size() > UINT32_MAX || data.entities.size() > UINT32_MAX)
	{
		error = "manifest entry count exceeds u32 range";
		return false;
	}

	manifest_strings strings;

	std::vector<world_staticmesh_entry> meshes;
	meshes.reserve(data.meshes.size());
	for(const auto& mesh : data.meshes)
	{
		meshes.push_back
		({
			.geometry = strings.add(mesh.geometry),
			.material = strings.add(mesh.material),
			.transform = mesh.transform
		});
	}

	std::vector<world_physics_entry> physics;
	physics.reserve(data.physics.size());
	for(const auto& entry : data.physics)
	{
		world_physics_entry out_entry{};
		out_entry.shape_type = entry.shape_type;
		out_entry.resource = strings.add(entry.resource);
		out_entry.center = entry.center;
		out_entry.rotation = entry.rotation;
		out_entry.half_extent = entry.half_extent;
		physics.push_back(out_entry);
	}

	for(const auto& entity : data.entities)
	{
		if(entity.blob.size() > UINT32_MAX)
		{
			error = "manifest entity blob exceeds u32 range";
			return false;
		}
	}

	if(strings.overflow || strings.bytes.size() > UINT32_MAX)
	{
		error = "manifest string table is too large";
		return false;
	}

	world_manifest_header header{};
	header.magic = world_manifest_magic;
	header.version = world_manifest_version;
	header.mesh_count = static_cast<u32>(meshes.size());
	header.phys_count = static_cast<u32>(physics.size());
	header.entity_count = static_cast<u32>(data.entities.size());
	header.string_table_size = static_cast<u32>(strings.bytes.size());

	out.clear();
	append_bytes(out, &header, sizeof(header));
	append_bytes(out, strings.bytes.data(), strings.bytes.size());
	append_bytes(out, meshes.data(), meshes.size() * sizeof(world_staticmesh_entry));
	append_bytes(out, physics.data(), physics.size() * sizeof(world_physics_entry));

	for(const auto& entity : data.entities)
	{
		world_entity_entry entry{};
		entry.class_id = entity.class_id;
		entry.blob_size = static_cast<u32>(entity.blob.size());
		entry.transform = entity.transform;
		append_bytes(out, &entry, sizeof(entry));
		append_bytes(out, entity.blob.data(), entity.blob.size());
	}

	return true;
}

bool write_world_manifest(const std::filesystem::path& path, const manifest_data& data, std::string& error)
{
	std::vector<u8> bytes;
	if(!build_world_manifest(data, bytes, error))
		return false;

	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	if(!out)
	{
		error = std::format("failed to open {} for writing", path.string());
		return false;
	}

	if(!bytes.empty())
		out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));

	if(!out)
	{
		error = std::format("failed to write {}", path.string());
		return false;
	}

	return true;
}

}
