#include <penumbra/asset_baker/material.hpp>

#include <penumbra/asset_baker/texture.hpp>
#include <penumbra/format/material.h>
#include <penumbra/resource.h>
#include <penumbra/resource_format.h>
#include <penumbra/base.h>

namespace penumbra::asset_baker
{

namespace
{

void set_error(String* error, const char* message)
{
	if(error)
		*error = str_from_cstr(message);
}

template<typename T>
Slice<const u8> bytes_of(const T* data, usize count)
{
	return {reinterpret_cast<const u8*>(data), count * sizeof(T)};
}

void append_bytes(Array<u8>* out, const void* data, usize size)
{
	if(size == 0)
		return;

	u8* dst = array_push_uninit(out, size);
	memcpy(dst, data, size);
}

struct material_builder
{
	Arena* arena;
	Array<format::dependency_entry> dependencies;
	Array<u8> strings;

	u32 add(String texture_path, texture_kind kind)
	{
		if(texture_path.len == 0)
			return format::invalid_dependency;

		if(strings.len > UINT32_MAX || texture_path.len > UINT32_MAX)
			return format::invalid_dependency;

		format::dependency_entry entry{};
		entry.kind = format::ref_kind::path;
		entry.tag = static_cast<u32>(kind);
		entry.expected_type = RESOURCE_TYPE_TEXTURE;
		entry.flags = 0;
		entry.path_offset = static_cast<u32>(strings.len);
		entry.path_length = static_cast<u32>(texture_path.len);
		append_bytes(&strings, texture_path.data, texture_path.len);
		array_push(&dependencies, entry);
		return static_cast<u32>(dependencies.len - 1);
	}
};

}

bool build_material_resource(
	Arena* arena,
	const material_desc& desc,
	Slice<u8>* out,
	String* error)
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

	material_builder builder{
		arena,
		array_init<format::dependency_entry>(arena, 4),
		array_init<u8>(arena, 64)
	};

	meta.albedo_dep = builder.add(desc.albedo_path, texture_kind::albedo);
	meta.mro_dep = builder.add(desc.mro_path, texture_kind::mro);
	meta.normalmap_dep = builder.add(desc.normalmap_path, texture_kind::normalmap);
	meta.emissive_dep = builder.add(desc.emissive_path, texture_kind::emissive);

	format::resource_section_input sections[3];
	usize section_count = 0;
	sections[section_count++] = {format::RESOURCE_SECTION_MATERIAL_META, 0u, bytes_of(&meta, 1)};

	if(builder.dependencies.len > 0)
	{
		sections[section_count++] = {
			format::RESOURCE_SECTION_DEPENDENCIES,
			0u,
			bytes_of(builder.dependencies.data, builder.dependencies.len)
		};
		sections[section_count++] = {
			format::RESOURCE_SECTION_STRINGS,
			0u,
			Slice<const u8>{builder.strings.data, builder.strings.len}
		};
	}

	if(!format::write_resource(
		RESOURCE_TYPE_MATERIAL,
		format::material_schema_version,
		{sections, section_count},
		arena,
		out,
		error))
	{
		if(error && error->len == 0)
			set_error(error, "failed to write material resource");
		return false;
	}

	return true;
}

}
