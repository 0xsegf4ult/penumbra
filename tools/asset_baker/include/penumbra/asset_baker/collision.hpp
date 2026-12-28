#pragma once

#include <penumbra/base.h>
#include <penumbra/math.h>

#include <string>
#include <vector>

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
	Slice<u8> blob;
};

bool build_collision_resource(const collision_input& input, std::vector<u8>& out, std::string& error);

}
