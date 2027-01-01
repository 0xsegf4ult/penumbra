#include <penumbra/asset_baker/collision.hpp>

#include <penumbra/format/collision.h>
#include <penumbra/resource.h>
#include <penumbra/resource_format.h>
#include <penumbra/base.h>
#include <penumbra/math.h>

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

}

bool build_collision_resource(
	Arena* arena,
	const collision_input& input,
	Slice<u8>* out,
	String* error)
{
	if(input.blob.len == 0)
	{
		set_error(error, "input blob empty");
		return false;
	}

	if(input.type != collision_input_type::compound)
	{
		set_error(error, "unsupported shape type");
		return false;
	}

	format::collision_meta meta{};
	meta.kind = (u32)format::collision_blob_kind::compound;
	meta.payload_bytes = static_cast<u32>(input.blob.len);
	meta.padding[0] = 0;
	meta.padding[1] = 0;

	const format::resource_section_input sections[] =
	{
		{format::RESOURCE_SECTION_COLLISION_META, 0u, bytes_of(&meta, 1)},
		{format::RESOURCE_SECTION_COLLISION_DATA, 0u, input.blob}
	};

	if(!format::write_resource(
		RESOURCE_TYPE_COLLISION,
		format::collision_schema_version,
		sections,
		arena,
		out,
		error))
	{
		return false;
	}

	return true;
}

}
