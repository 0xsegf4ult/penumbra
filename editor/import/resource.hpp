#pragma once

#include <penumbra/renderer_geometry.h>
#include <penumbra/resource.h>
#include <penumbra/base.h>
#include <penumbra/math.h>

namespace penumbra
{

struct geometry_full_vertex
{
	Vec3f pos;
	Vec3f nrm;
	Vec4f tan;
	Vec2f uv;
	u32 joints[4];
	Vec4f weights;
};

struct geometry_import_context
{
	Arena* arena{nullptr};
	String name;

	Array<geometry_full_vertex> vertices;
	Array<u32> indices;

	Array<geom_position_format> vertex_pos;
	Array<geom_uv_format> vertex_uv;
	Array<geom_nor_tan_format> vertex_nor_tan;
	Array<geom_skinned_format> vertex_skinned;
	Array<geom_index_format> index;
	Array<geom_cluster_format> cluster;
	Array<geom_lod_format> lod;

	bool has_normals{false};
	bool has_tangents{false};
	bool is_skinned{false};
};

inline geometry_import_context geometry_import_context_init(Arena* arena)
{
	geometry_import_context ctx{};
	ctx.arena = arena;
	ctx.vertices = array_init<geometry_full_vertex>(arena, 64);
	ctx.indices = array_init<u32>(arena, 128);
	ctx.vertex_pos = array_init<geom_position_format>(arena, 64);
	ctx.vertex_uv = array_init<geom_uv_format>(arena, 64);
	ctx.vertex_nor_tan = array_init<geom_nor_tan_format>(arena, 64);
	ctx.vertex_skinned = array_init<geom_skinned_format>(arena, 64);
	ctx.index = array_init<geom_index_format>(arena, 128);
	ctx.cluster = array_init<geom_cluster_format>(arena, 16);
	ctx.lod = array_init<geom_lod_format>(arena, 8);
	return ctx;
}

constexpr u32 geometry_max_lod_count = 8;

struct geometry_full_lod
{
	s32 vertex_offset;
	u32 vertex_count;
	u32 index_offset;
	u32 index_count;
};

// remaps and optimizes lod0 in place; returns the packed vertex stream for lod-chain generation
Array<geometry_full_vertex> geometry_prepare(geometry_import_context& ctx);

// meshletizes every lod in `lods`, packs pos/uv/nor_tan/index/cluster streams and uploads
// the result through the resource manager
ResourceID geometry_meshletize_import(geometry_import_context& ctx, Slice<const geometry_full_lod> lods,
                                      Array<geometry_full_vertex>& remap_vertices);

}
