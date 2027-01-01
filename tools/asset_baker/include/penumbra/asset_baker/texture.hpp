#pragma once

#include <penumbra/format/texture.h>
#include <penumbra/gpu.h>
#include <penumbra/base.h>

namespace penumbra::asset_baker
{

enum class texture_kind : u32
{
	albedo = 0,
	mro = 1,
	normalmap = 2,
	emissive = 3
};

constexpr const char* texture_kind_names[] =
{
	"albedo",
	"mro",
	"normal",
	"emissive"
};

constexpr u32 texture_mip_levels(u32 width, u32 height)
{
	u32 result = 1;

	while(width > 4 || height > 4)
	{
		result++;
		width /= 2;
		height /= 2;
	}

	return result;
}

// Decodes an encoded image (PNG/JPEG/...) and bakes it into a compressed texture resource.
bool build_texture_resource_from_image(
	Arena* arena,
	Slice<const u8> file_bytes,
	texture_kind kind,
	Slice<u8>* out,
	String* error = nullptr);

// Bakes RGBA8 pixels into a compressed, mip-chained texture resource.
bool build_texture_resource_from_pixels(
	Arena* arena,
	u32 width,
	u32 height,
	Slice<const u8> rgba8_pixels,
	u32 original_channels,
	texture_kind kind,
	Slice<u8>* out,
	String* error = nullptr);

// Wraps already-compressed texture data into an engine texture resource.
struct texture_data_desc
{
	GPUFormat format{GPU_FORMAT_UNDEFINED};
	format::texture_dimension dimension{format::texture_dimension::d2};
	u32 width{0};
	u32 height{0};
	u32 depth{1};
	u32 mip_count{1};
	u32 layer_count{1};
	Slice<const u8> data;
	Slice<const format::texture_subresource> subresources;
};

bool build_texture_resource(
	Arena* arena,
	const texture_data_desc& desc,
	Slice<u8>* out,
	String* error = nullptr);

bool write_texture_asset(
	Arena* arena,
	String path,
	const texture_data_desc& desc,
	String* error = nullptr);

}
