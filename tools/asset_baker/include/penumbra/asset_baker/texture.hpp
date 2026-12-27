#pragma once

#include <penumbra/format/texture.hpp>
#include <penumbra/gpu.hpp>
#include <penumbra/types.hpp>

#include <filesystem>
#include <span>
#include <string>
#include <vector>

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
	std::span<const u8> file_bytes,
	texture_kind kind,
	std::vector<u8>& out,
	std::string& error);

// Bakes RGBA8 pixels into a compressed, mip-chained texture resource.
bool build_texture_resource_from_pixels(
	u32 width,
	u32 height,
	std::span<const u8> rgba8_pixels,
	u32 original_channels,
	texture_kind kind,
	std::vector<u8>& out,
	std::string& error);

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
	std::span<const u8> data;
	std::span<const format::texture_subresource> subresources;
};

bool build_texture_resource(
	const texture_data_desc& desc,
	std::vector<u8>& out,
	std::string& error);

bool write_texture_asset(
	const std::filesystem::path& path,
	const texture_data_desc& desc,
	std::string& error);

}
