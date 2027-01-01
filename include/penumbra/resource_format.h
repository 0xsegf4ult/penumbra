#pragma once

#include <penumbra/resource_id.h>
#include <penumbra/base.h>

namespace penumbra::format {

constexpr u32 resource_magic = 0x53455250; // "PRES"
constexpr u16 resource_version = 2;
constexpr u32 resource_section_alignment = 16;
constexpr u32 invalid_dependency = ~0u;

// Resource section kinds. Values are stable and grouped by owner format.
enum resource_section_kind : u32 {
	RESOURCE_SECTION_DEPENDENCIES		= 0x1000,
	RESOURCE_SECTION_STRINGS		= 0x1001,

	RESOURCE_SECTION_GEOMETRY_META		= 0x2000,
	RESOURCE_SECTION_GEOMETRY_LOD		= 0x2001,
	RESOURCE_SECTION_GEOMETRY_CLUSTER	= 0x2002,
	RESOURCE_SECTION_GEOMETRY_VERTEX_POS	= 0x2003,
	RESOURCE_SECTION_GEOMETRY_VERTEX_UV	= 0x2004,
	RESOURCE_SECTION_GEOMETRY_VERTEX_NOR_TAN = 0x2005,
	RESOURCE_SECTION_GEOMETRY_VERTEX_SKINNED = 0x2006,
	RESOURCE_SECTION_GEOMETRY_INDEX		= 0x2007,

	RESOURCE_SECTION_TEXTURE_META		= 0x3000,
	RESOURCE_SECTION_TEXTURE_SUBRESOURCES	= 0x3001,
	RESOURCE_SECTION_TEXTURE_DATA		= 0x3002,

	RESOURCE_SECTION_MATERIAL_META		= 0x4000,

	RESOURCE_SECTION_COLLISION_META		= 0x5000,
	RESOURCE_SECTION_COLLISION_DATA		= 0x5001,
};

struct resource_header {
	u32 magic;
	u16 version;
	resource_type type;
	u16 schema_version;
	u16 flags;
	u32 checksum;
	u64 payload_size;
	u32 header_size;
	u32 section_count;
};

static_assert(sizeof(resource_header) == 32, "resource_header layout changed");

struct resource_section {
	u32 kind;
	u32 flags;
	u64 offset;
	u64 size;
};

static_assert(sizeof(resource_section) == 24, "resource_section layout changed");

enum class ref_kind : u32 {
	path = 0
};

struct dependency_entry {
	ref_kind kind;
	u32 tag;
	u16 expected_type;
	u16 flags;
	u32 path_offset;
	u32 path_length;
};

static_assert(sizeof(dependency_entry) == 20, "dependency_entry layout changed");

struct resource_view {
	resource_header header{};
	const u8* sections_data{nullptr};
	u32 section_count{0u};
	const u8* payload{nullptr};
	u64 payload_size{0u};

	bool find_section(u32 kind, resource_section& out) const
	{
		if(!sections_data)
			return false;

		for(u32 i = 0; i < section_count; i++)
		{
			resource_section section{};
			memcpy(&section, sections_data + static_cast<usize>(i) * sizeof(resource_section), sizeof(section));
			if(section.kind == kind)
			{
				out = section;
				return true;
			}
		}

		return false;
	}

	Slice<const u8> section(u32 kind) const
	{
		resource_section description{};
		if(!find_section(kind, description) || description.size > payload_size || description.offset > payload_size - description.size)
			return {};

		return {payload + description.offset, static_cast<usize>(description.size)};
	}
};

struct resource_section_input {
	u32 kind{0u};
	u32 flags{0u};
	Slice<const u8> data;
};

template<typename T>
bool read_section_object(const resource_view& view, u32 kind, T& out)
{
	auto bytes = view.section(kind);
	if(bytes.len != sizeof(T))
		return false;

	memcpy(&out, bytes.data, sizeof(T));
	return true;
}

u32 resource_checksum(Slice<const u8> bytes);

bool write_resource(
	resource_type type,
	u16 schema_version,
	Slice<const resource_section_input> sections,
	Arena* arena,
	Slice<u8>* out,
	String* error = nullptr);

bool validate_resource(
	Slice<const u8> file,
	resource_view& out_view,
	Arena* arena,
	String* error = nullptr);

}
