#pragma once

#include <penumbra/resource_format.hpp>

namespace penumbra::format
{

constexpr u16 geometry_schema_version = 1;

enum class geometry_vertex_format : u32
{
	static_mesh = 0,
	skinned = 1
};

struct geometry_meta
{
	u32 vertex_format;
	u32 vertex_count;
	u32 index_count;
	u32 cluster_count;
	u32 lod_count;
	u32 l0_cluster_count;
	u32 index_width;
	u32 reserved;
	float sphere[4];
};

static_assert(sizeof(geometry_meta) == 48, "geometry_meta layout changed");

}
