#pragma once

#include <penumbra/base.h>
#include <penumbra/math.h>

namespace penumbra::asset_baker
{

enum class collision_input_type : u32
{
	hull = 0,
	mesh = 1,
	compound = 2
};

struct collision_input
{
	collision_input_type type;
	Slice<const u8> blob;
};

bool build_collision_resource(
	Arena* arena,
	const collision_input& input,
	Slice<u8>* out,
	String* error = nullptr);

}
