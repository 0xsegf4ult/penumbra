#pragma once

#include <penumbra/resource_format.hpp>

namespace penumbra::format
{

constexpr u16 texture_schema_version = 1;
constexpr u32 invalid_texture_layer = ~0u;

enum class texture_dimension : u32
{
	d2 = 0,
	d2_array = 1,
	d3 = 2,
	cube = 3
};

enum class texture_format : u32
{
	undefined = 0,
	r8_unorm,
	rg8_unorm,
	rgba8_unorm,
	rgba8_srgb,
	bgra8_srgb,
	rg16_sfloat,
	d16_unorm,
	d32_sfloat,
	r32_uint,
	b10gr11_ufloat,
	rgba16_sfloat,
	rgb10a2_unorm,
	bc4_unorm,
	bc5_unorm,
	bc6h_ufloat,
	bc7_unorm,
	bc7_srgb,
	count
};

struct texture_meta
{
	u32 dimension;
	u32 format;
	u32 width;
	u32 height;
	u32 depth;
	u32 mip_count;
	u32 layer_count;
	u32 subresource_count;
};

static_assert(sizeof(texture_meta) == 32, "texture_meta layout changed");

struct texture_subresource
{
	u32 mip;
	u32 layer;
	u32 width;
	u32 height;
	u32 depth;
	u32 reserved;
	u64 offset;
	u64 size;
};

static_assert(sizeof(texture_subresource) == 40, "texture_subresource layout changed");

u64 texture_format_size(texture_format format, u32 width, u32 height, u32 depth);

}
