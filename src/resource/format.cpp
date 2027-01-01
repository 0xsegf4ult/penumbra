#include <penumbra/resource_format.h>
#include <penumbra/format/texture.h>

namespace penumbra::format
{

namespace
{

u32 checksum_step(u32 hash, const u8* data, usize size)
{
	for(usize i = 0; i < size; i++)
	{
		hash ^= static_cast<u32>(data[i]);
		hash *= 0x1000193u;
	}

	return hash;
}

void set_error(String* error, String message)
{
	if(error)
		*error = message;
}

}

u32 resource_checksum(Slice<const u8> bytes)
{
	return checksum_step(0x811c9dc5u, bytes.data, bytes.len);
}

bool write_resource(
	resource_type type,
	u16 schema_version,
	Slice<const resource_section_input> sections,
	Arena* arena,
	Slice<u8>* out,
	String* error)
{
	if(type >= RESOURCE_TYPE_COUNT)
	{
		set_error(error, "invalid resource type");
		return false;
	}

	if(sections.len > 1024)
	{
		set_error(error, "too many resource sections");
		return false;
	}

	u64 payload_size = 0;
	for(usize i = 0; i < sections.len; i++)
	{
		const auto& input = sections[i];
		if(input.data.len == 0)
		{
			set_error(error, "resource section is empty");
			return false;
		}

		for(usize j = 0; j < i; j++)
		{
			if(sections[j].kind == input.kind)
			{
				set_error(error, "duplicate resource section kind");
				return false;
			}
		}

		payload_size = align_up(payload_size, resource_section_alignment);
		if(input.data.len > UINT64_MAX - payload_size)
		{
			set_error(error, "resource payload size overflow");
			return false;
		}
		payload_size += input.data.len;
	}

	const u64 table_size = sections.len * sizeof(resource_section);
	const u64 header_size = align_up(sizeof(resource_header) + table_size, resource_section_alignment);

	if(header_size > UINT64_MAX - payload_size)
	{
		set_error(error, "resource size overflow");
		return false;
	}

	const u64 total_size = header_size + payload_size;
	if(total_size > USIZE_MAX)
	{
		set_error(error, "resource size overflow");
		return false;
	}

	resource_header header{};
	header.magic = resource_magic;
	header.version = resource_version;
	header.type = type;
	header.schema_version = schema_version;
	header.flags = 0;
	header.header_size = static_cast<u32>(header_size);
	header.section_count = static_cast<u32>(sections.len);
	header.checksum = 0;
	header.payload_size = payload_size;

	u8* buffer = arena_push<u8>(arena, static_cast<usize>(total_size));
	memcpy(buffer, &header, sizeof(header));

	u64 payload_offset = 0;
	for(usize i = 0; i < sections.len; i++)
	{
		const auto& input = sections[i];
		payload_offset = align_up(payload_offset, resource_section_alignment);

		resource_section section{};
		section.kind = input.kind;
		section.flags = input.flags;
		section.offset = payload_offset;
		section.size = input.data.len;
		memcpy(buffer + sizeof(resource_header) + i * sizeof(resource_section), &section, sizeof(section));

		memcpy(buffer + static_cast<usize>(header_size + payload_offset), input.data.data, input.data.len);
		payload_offset += input.data.len;
	}

	const u32 checksum = checksum_step(
		checksum_step(0x811c9dc5u, buffer, sizeof(resource_header)),
		buffer + sizeof(resource_header),
		static_cast<usize>(table_size));
	memcpy(buffer + offsetof(resource_header, checksum), &checksum, sizeof(checksum));

	if(out)
		*out = {buffer, static_cast<usize>(total_size)};

	return true;
}

bool validate_resource(Slice<const u8> file, resource_view& out_view, Arena* arena, String* error)
{
	(void)arena;

	if(file.len < sizeof(resource_header))
	{
		set_error(error, "file is smaller than resource header");
		return false;
	}

	resource_header header{};
	memcpy(&header, file.data, sizeof(header));

	if(header.magic != resource_magic)
	{
		set_error(error, "invalid resource magic");
		return false;
	}

	if(header.version != resource_version)
	{
		set_error(error, "unsupported resource version");
		return false;
	}

	if(header.type >= RESOURCE_TYPE_COUNT)
	{
		set_error(error, "invalid resource type");
		return false;
	}

	if(header.header_size < sizeof(resource_header) || header.header_size > file.len)
	{
		set_error(error, "invalid resource header size");
		return false;
	}

	if(header.header_size % resource_section_alignment != 0u)
	{
		set_error(error, "misaligned resource header");
		return false;
	}

	const u64 section_table_size = static_cast<u64>(header.section_count) * sizeof(resource_section);
	if(section_table_size > header.header_size - sizeof(resource_header))
	{
		set_error(error, "resource section table exceeds header");
		return false;
	}

	if(header.payload_size != file.len - header.header_size)
	{
		set_error(error, "resource payload size does not match file size");
		return false;
	}

	resource_header checksum_header = header;
	checksum_header.checksum = 0;
	u32 checksum = checksum_step(0x811c9dc5u, reinterpret_cast<const u8*>(&checksum_header), sizeof(checksum_header));
	checksum = checksum_step(checksum, file.data + sizeof(resource_header), static_cast<usize>(section_table_size));
	if(checksum != header.checksum)
	{
		set_error(error, "resource header checksum mismatch");
		return false;
	}

	u64 previous_end = 0;
	for(u32 i = 0; i < header.section_count; i++)
	{
		resource_section section{};
		memcpy(&section, file.data + sizeof(resource_header) + static_cast<usize>(i) * sizeof(resource_section), sizeof(section));

		if(section.size == 0)
		{
			set_error(error, "resource section is empty");
			return false;
		}

		if(section.offset % resource_section_alignment != 0u)
		{
			set_error(error, "resource section is misaligned");
			return false;
		}

		if(section.offset < previous_end)
		{
			set_error(error, "resource sections overlap or are unordered");
			return false;
		}

		if(section.offset > header.payload_size || section.size > header.payload_size - section.offset)
		{
			set_error(error, "resource section exceeds payload");
			return false;
		}

		for(u32 j = 0; j < i; j++)
		{
			resource_section other{};
			memcpy(&other, file.data + sizeof(resource_header) + static_cast<usize>(j) * sizeof(resource_section), sizeof(other));
			if(other.kind == section.kind)
			{
				set_error(error, "duplicate resource section kind");
				return false;
			}
		}

		previous_end = section.offset + section.size;
	}

	out_view.header = header;
	out_view.sections_data = file.data + sizeof(resource_header);
	out_view.section_count = header.section_count;
	out_view.payload = file.data + header.header_size;
	out_view.payload_size = header.payload_size;
	return true;
}

u64 texture_format_size(texture_format format, u32 width, u32 height, u32 depth)
{
	u32 block_dim = 1u;
	u32 block_size = 1u;

	switch(format)
	{
	case texture_format::r8_unorm:							block_size = 1u; break;
	case texture_format::rg8_unorm:
	case texture_format::d16_unorm:							block_size = 2u; break;
	case texture_format::rgba8_unorm:
	case texture_format::rgba8_srgb:
	case texture_format::bgra8_srgb:
	case texture_format::rg16_sfloat:
	case texture_format::d32_sfloat:
	case texture_format::r32_uint:
	case texture_format::b10gr11_ufloat:
	case texture_format::rgba16_sfloat:
	case texture_format::rgb10a2_unorm:						block_size = 4u; break;
	case texture_format::bc4_unorm:							block_dim = 4u; block_size = 8u; break;
	case texture_format::bc5_unorm:
	case texture_format::bc6h_ufloat:
	case texture_format::bc7_unorm:
	case texture_format::bc7_srgb:							block_dim = 4u; block_size = 16u; break;
	default:										return 0u;
	}

	const u64 w_raw = (width + block_dim - 1u) / block_dim;
	const u64 h_raw = (height + block_dim - 1u) / block_dim;
	const u64 w = w_raw > 1u ? w_raw : 1u;
	const u64 h = h_raw > 1u ? h_raw : 1u;
	const u64 d = depth > 1u ? depth : 1u;

	if(w > UINT64_MAX / h)
		return 0u;
	const u64 pixels = w * h;
	if(pixels > UINT64_MAX / d)
		return 0u;
	const u64 blocks = pixels * d;
	if(blocks > UINT64_MAX / block_size)
		return 0u;

	return blocks * block_size;
}

}
