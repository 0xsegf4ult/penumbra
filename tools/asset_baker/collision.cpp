#include <penumbra/asset_baker/collision.hpp>

#include <penumbra/format/collision.hpp>
#include <penumbra/resource.hpp>
#include <penumbra/resource_format.hpp>
#include <penumbra/base.h>
#include <penumbra/math.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <numeric>
#include <string>
#include <vector>

using std::memcpy;

namespace penumbra::asset_baker
{

template<typename T>
std::span<const u8> bytes_of(const T* data, usize count)
{
	return {reinterpret_cast<const u8*>(data), count * sizeof(T)};
}

bool build_collision_resource(const collision_input& input, std::vector<u8>& out, std::string& error)
{
	if(!input.blob)
	{
		error = "input blob empty";
		return false;
	}

	if(input.type != collision_input_type::compound)
	{
		error = "unsupported shape type";
		return false;
	}

	format::collision_meta meta{};
	meta.kind = (u32)format::collision_blob_kind::compound;
	meta.payload_bytes = input.blob.len;
	meta.padding[0] = 0;
	meta.padding[1] = 0;

	const format::resource_section_input sections[] =
	{
		{format::RESOURCE_SECTION_COLLISION_META, 0u, bytes_of(&meta, 1)},
		{format::RESOURCE_SECTION_COLLISION_DATA, 0u, bytes_of(input.blob.data, input.blob.len)}
	};

	const char* write_error = nullptr;
	if(!format::write_resource(RESOURCE_TYPE_COLLISION, format::collision_schema_version, sections, out, &write_error))
	{
		error = write_error ? write_error : "failed to write collision resource";
		return false;
	}

	return true;
}

}
