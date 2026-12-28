#pragma once

#include <penumbra/base.h>
#include <penumbra/math.h>
#include <penumbra/resource_id.hpp>

namespace penumbra
{

enum geometry_vertex_format : u32
{
        VERTEX_FORMAT_STATIC,
        VERTEX_FORMAT_SKINNED
};

using geom_position_format = Vec3f;
using geom_uv_format = Vec2f;
using geom_nor_tan_format = u64;
using geom_index_format = u8;

struct geom_lod_format
{
        u32 cluster_offset;
        u32 cluster_count;
};

struct geom_cluster_format
{
        s32 vertex_offset;
        u32 vertex_count;
        u32 index_offset;
        u32 index_count;

        Vec4f sphere;
        Vec4f cone;
};

struct geom_skinned_format
{
        Vec3f pos;
        float enc_tangent;
        Vec2f uv;
        u32 oct_normal;
        u32 joints;
        Vec4f weights;
};

static_assert(sizeof(geom_position_format) == 12, "geom_position_format layout changed");
static_assert(sizeof(geom_uv_format) == 8, "geom_uv_format layout changed");
static_assert(sizeof(geom_nor_tan_format) == 8, "geom_nor_tan_format layout changed");
static_assert(sizeof(geom_index_format) == 1, "geom_index_format layout changed");
static_assert(sizeof(geom_lod_format) == 8, "geom_lod_format layout changed");
static_assert(sizeof(geom_cluster_format) == 48, "geom_cluster_format layout changed");
static_assert(sizeof(geom_skinned_format) == 48, "geom_skinned_format layout changed");

struct geometry_resource
{
        u32 vertex_offset;
        u32 vertex_count;
        u32 index_offset;
        u32 index_count;
        u32 cluster_offset;
        u32 cluster_count;
        u32 l0_cluster_count;
        u32 lod_offset;
        u32 lod_count;
        Vec4f sphere;
        u64 syncval;
        bool skinned_vertex;
};

struct geometry_import_desc
{
	const geom_position_format* vertex_pos{nullptr};
	const geom_uv_format* vertex_uv{nullptr};
	const geom_nor_tan_format* vertex_nor_tan{nullptr};
	const geom_skinned_format* vertex_skinned{nullptr};
	const geom_index_format* index{nullptr};
	const geom_cluster_format* cluster{nullptr};
	const geom_lod_format* lod{nullptr};

	u32 vertex_count;
	u32 index_count;
	u32 cluster_count;
       	u32 lod_count;
	u32 l0_cluster_count;

	Vec4f sphere;
};

ResourceID renderer_create_runtime_geometry(const geometry_import_desc& desc);

}

