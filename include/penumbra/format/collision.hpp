#pragma once

#include <penumbra/resource_format.hpp>

namespace penumbra::format
{

constexpr u16 collision_schema_version = 1;

enum class collision_blob_kind : u32
{
	hull = 0,
	mesh = 1,
	compound = 2
};

struct collision_meta
{
	u32 kind;
	u32 payload_bytes;
	u32 padding[2];
};

static_assert(sizeof(collision_meta) == 16, "collision_meta layout changed");

}
