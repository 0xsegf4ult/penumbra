#include <penumbra/asset_baker/material.hpp>

#include <penumbra/asset_baker/texture.hpp>
#include <penumbra/format/material.hpp>
#include <penumbra/resource.hpp>
#include <penumbra/resource_format.hpp>
#include <penumbra/types.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace penumbra::asset_baker
{

namespace
{

template<typename T>
std::span<const u8> bytes_of(const T* data, size_t count)
{
	return {reinterpret_cast<const u8*>(data), count * sizeof(T)};
}

void append_bytes(std::vector<u8>& out, const void* data, size_t size)
{
	if(size == 0)
		return;

	const auto* bytes = static_cast<const u8*>(data);
	out.insert(out.end(), bytes, bytes + size);
}

}

bool build_material_resource(const material_desc& desc, std::vector<u8>& out, std::string& error)
{
	format::material_meta meta{};
	meta.albedo[0] = desc.albedo.x;
	meta.albedo[1] = desc.albedo.y;
	meta.albedo[2] = desc.albedo.z;
	meta.albedo[3] = desc.albedo.w;
	meta.roughness = desc.roughness;
	meta.metallic = desc.metallic;
	meta.normal = desc.normal;
	meta.reflectivity = desc.reflectivity;
	meta.alpha_cf = desc.alpha_cutoff;
	meta.emissive[0] = desc.emissive.x;
	meta.emissive[1] = desc.emissive.y;
	meta.emissive[2] = desc.emissive.z;
	meta.flags = desc.flags;
	meta.albedo_dep = format::invalid_dependency;
	meta.mro_dep = format::invalid_dependency;
	meta.normalmap_dep = format::invalid_dependency;
	meta.emissive_dep = format::invalid_dependency;
	meta.clearcoat_factor = desc.clearcoat_factor;
	meta.clearcoat_roughness_factor = desc.clearcoat_roughness_factor;

	std::vector<format::dependency_entry> dependencies;
	std::vector<u8> strings;

	auto add_dependency = [&](std::string_view texture_path, texture_kind kind) -> u32
	{
		if(texture_path.empty())
			return format::invalid_dependency;

		if(strings.size() > UINT32_MAX || texture_path.size() > UINT32_MAX)
			return format::invalid_dependency;

		format::dependency_entry entry{};
		entry.kind = format::ref_kind::path;
		entry.tag = static_cast<u32>(kind);
		entry.expected_type = RESOURCE_TYPE_TEXTURE;
		entry.flags = 0;
		entry.path_offset = static_cast<u32>(strings.size());
		entry.path_length = static_cast<u32>(texture_path.size());
		append_bytes(strings, texture_path.data(), texture_path.size());
		dependencies.push_back(entry);
		return static_cast<u32>(dependencies.size() - 1);
	};

	meta.albedo_dep = add_dependency(desc.albedo_path, texture_kind::albedo);
	meta.mro_dep = add_dependency(desc.mro_path, texture_kind::mro);
	meta.normalmap_dep = add_dependency(desc.normalmap_path, texture_kind::normalmap);
	meta.emissive_dep = add_dependency(desc.emissive_path, texture_kind::emissive);

	std::vector<format::resource_section_input> sections;
	sections.push_back({format::RESOURCE_SECTION_MATERIAL_META, 0u, bytes_of(&meta, 1)});

	if(!dependencies.empty())
	{
		sections.push_back({
			format::RESOURCE_SECTION_DEPENDENCIES,
			0u,
			bytes_of(dependencies.data(), dependencies.size())
		});
		sections.push_back({
			format::RESOURCE_SECTION_STRINGS,
			0u,
			std::span<const u8>{strings.data(), strings.size()}
		});
	}

	const char* write_error = nullptr;
	if(!format::write_resource(RESOURCE_TYPE_MATERIAL, format::material_schema_version, sections, out, &write_error))
	{
		error = write_error ? write_error : "failed to write material resource";
		return false;
	}

	return true;
}

}
