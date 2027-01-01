#pragma once

#include <penumbra/base.h>
#include <penumbra/math.h>

namespace penumbra::asset_baker
{

struct geometry_vertex
{
	Vec3f pos;
	Vec3f nrm;
	Vec4f tan;
	Vec2f uv;
	u32 joints[4];
	Vec4f weights;
};

enum class geometry_topology : u32
{
	triangles = 0,
	triangle_strip = 1,
	triangle_fan = 2
};

struct geometry_input
{
	Slice<const geometry_vertex> vertices;
	Slice<const u32> indices{};
	geometry_topology topology{geometry_topology::triangles};
};

// Builds a meshletized, LOD-chained geometry resource from triangle vertex/index data.
// When `indices` is empty, sequential indices 0..vertex_count-1 are used.
bool build_geometry_resource(
	Arena* arena,
	const geometry_input& input,
	Slice<u8>* out,
	String* error = nullptr);

}
