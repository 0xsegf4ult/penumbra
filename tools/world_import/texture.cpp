#include "world_import.hpp"

#include <penumbra/gpu.hpp>
#include <penumbra/math/vector.hpp>
#include <penumbra/math/utility.hpp>
#include <penumbra/format/texture.hpp>
#include <penumbra/renderer_material.hpp>
#include <penumbra/resource.hpp>
#include <penumbra/resource_format.hpp>
#include <penumbra/types.hpp>

#include <ispc_texcomp.h>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <span>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

using std::memcpy;

namespace penumbra::world_import
{

namespace
{

constexpr u32 get_mip_levels(u32 w, u32 h)
{
	u32 result = 1;

	while(w > 4 || h > 4)
	{
		result++;
		w /= 2;
		h /= 2;
	}

	return result;
}

constexpr GPUFormat src_format_from_kind[] =
{
	GPU_FORMAT_RGBA8_SRGB,
	GPU_FORMAT_RGBA8_UNORM,
	GPU_FORMAT_RG8_UNORM,
	GPU_FORMAT_RGBA8_SRGB
};

constexpr GPUFormat dst_format_from_kind[] =
{
	GPU_FORMAT_BC7_SRGB,
	GPU_FORMAT_BC7_UNORM,
	GPU_FORMAT_BC5_UNORM,
	GPU_FORMAT_BC7_SRGB
};

enum class ImageChannel : u8
{
	none = 0,
	R = 1,
	G = 2,
	B = 3,
	A = 4
};

constexpr ImageChannel type_remaps[][4] =
{
	{ImageChannel::R, ImageChannel::G, ImageChannel::B, ImageChannel::A},
	{ImageChannel::G, ImageChannel::B, ImageChannel::R, ImageChannel::A},
	{ImageChannel::R, ImageChannel::G, ImageChannel::none, ImageChannel::none},
	{ImageChannel::R, ImageChannel::G, ImageChannel::B, ImageChannel::A}
};

struct subres_info
{
	u32 width;
	u32 height;
	u32 level;
	u32 layer;
	u32 byte_offset;
	u32 size_bytes;
};

u32 format_size(GPUFormat fmt, u32 w, u32 h)
{
	const u32 bd = gpu_format_blockdim(fmt);
	const u32 bw = std::max((w + bd - 1) / bd, 1u);
	const u32 bh = std::max((h + bd - 1) / bd, 1u);
	return bw * bh * gpu_format_blocksize(fmt);
}

template<typename T>
std::span<const u8> bytes_of(const T* data, size_t count)
{
	return {reinterpret_cast<const u8*>(data), count * sizeof(T)};
}

bool copy_file_bytes(const std::filesystem::path& path, std::vector<u8>& out, std::string& error)
{
	std::ifstream in(path, std::ios::binary | std::ios::ate);
	if(!in)
	{
		error = std::format("failed to open image file {}", path.string());
		return false;
	}

	const auto size = in.tellg();
	if(size < 0)
	{
		error = std::format("failed to stat image file {}", path.string());
		return false;
	}

	out.resize(static_cast<size_t>(size));
	in.seekg(0);
	if(size > 0 && !in.read(reinterpret_cast<char*>(out.data()), size))
	{
		error = std::format("failed to read image file {}", path.string());
		return false;
	}

	return true;
}

bool copy_file_slice(const std::filesystem::path& path, u64 offset, size_t length, std::vector<u8>& out, std::string& error)
{
	std::ifstream in(path, std::ios::binary);
	if(!in)
	{
		error = std::format("failed to open buffer file {}", path.string());
		return false;
	}

	in.seekg(static_cast<std::streamoff>(offset));
	out.resize(length);
	if(length > 0 && !in.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(length)))
	{
		error = std::format("failed to read buffer slice from {}", path.string());
		return false;
	}

	return true;
}

void copy_byte_span(std::span<const std::byte> bytes, std::vector<u8>& out)
{
	out.resize(bytes.size());
	if(!bytes.empty())
		memcpy(out.data(), bytes.data(), bytes.size());
}

bool read_image_buffer_view(const fastgltf::Asset& asset, const std::filesystem::path& base_dir, size_t buffer_view_index, std::vector<u8>& out, std::string& error)
{
	if(buffer_view_index >= asset.bufferViews.size())
	{
		error = "image bufferView index is out of range";
		return false;
	}

	const auto& bv = asset.bufferViews[buffer_view_index];
	if(bv.bufferIndex >= asset.buffers.size())
	{
		error = "image bufferView references an invalid buffer";
		return false;
	}

	const auto& buffer = asset.buffers[bv.bufferIndex];
	bool handled = false;

	std::visit([&](const auto& source)
	{
		using T = std::decay_t<decltype(source)>;

		if constexpr(std::is_same_v<T, fastgltf::sources::Array>)
		{
			if(bv.byteOffset + bv.byteLength > source.bytes.size())
			{
				error = "image bufferView is out of bounds";
				return;
			}
			const auto* ptr = reinterpret_cast<const u8*>(source.bytes.data()) + bv.byteOffset;
			out.assign(ptr, ptr + bv.byteLength);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::Vector>)
		{
			if(bv.byteOffset + bv.byteLength > source.bytes.size())
			{
				error = "image bufferView is out of bounds";
				return;
			}
			const auto* ptr = reinterpret_cast<const u8*>(source.bytes.data()) + bv.byteOffset;
			out.assign(ptr, ptr + bv.byteLength);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::ByteView>)
		{
			if(bv.byteOffset + bv.byteLength > source.bytes.size())
			{
				error = "image bufferView is out of bounds";
				return;
			}
			const auto* ptr = reinterpret_cast<const u8*>(source.bytes.data()) + bv.byteOffset;
			out.assign(ptr, ptr + bv.byteLength);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::URI>)
		{
			if(!source.uri.isLocalPath())
			{
				error = "unsupported non-local buffer URI";
				return;
			}
			handled = copy_file_slice(base_dir / source.uri.fspath(), source.fileByteOffset + bv.byteOffset, bv.byteLength, out, error);
		}
	}, buffer.data);

	if(!handled && error.empty())
		error = "unsupported buffer data source";

	return handled;
}

bool load_image_bytes(const fastgltf::Asset& asset, const std::filesystem::path& base_dir, size_t image_index, std::vector<u8>& out, std::string& error)
{
	if(image_index >= asset.images.size())
	{
		error = "image index is out of range";
		return false;
	}

	const auto& image = asset.images[image_index];
	bool handled = false;

	std::visit([&](const auto& source)
	{
		using T = std::decay_t<decltype(source)>;

		if constexpr(std::is_same_v<T, fastgltf::sources::BufferView>)
		{
			handled = read_image_buffer_view(asset, base_dir, source.bufferViewIndex, out, error);
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::Array>)
		{
			copy_byte_span(std::span{source.bytes.data(), source.bytes.size()}, out);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::Vector>)
		{
			copy_byte_span(std::span{source.bytes.data(), source.bytes.size()}, out);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::ByteView>)
		{
			copy_byte_span(source.bytes, out);
			handled = true;
		}
		else if constexpr(std::is_same_v<T, fastgltf::sources::URI>)
		{
			if(!source.uri.isLocalPath())
			{
				error = "unsupported non-local image URI";
				return;
			}
			handled = copy_file_bytes(base_dir / source.uri.fspath(), out, error);
		}
	}, image.data);

	if(!handled && error.empty())
		error = "unsupported image data source";

	return handled;
}

struct InputRGBA8Unorm
{
	static constexpr u32 bpp = 4;

	static vec4 sample(const std::vector<u8>& pixels, const subres_info& subres, u32 x, u32 y)
	{
		const u8* p = pixels.data() + subres.byte_offset + (y * subres.width + x) * bpp;
		return vec4{static_cast<float>(p[0]), static_cast<float>(p[1]), static_cast<float>(p[2]), static_cast<float>(p[3])} * (1.0f / 255.0f);
	}

	static void write(std::vector<u8>& pixels, const subres_info& subres, u32 x, u32 y, const vec4& value)
	{
		const vec4 clamped = vec4::clamp(vec4::round(value * 255.0f), vec4{0.0f}, vec4{255.0f});
		u8* p = pixels.data() + subres.byte_offset + (y * subres.width + x) * bpp;
		p[0] = static_cast<u8>(clamped.x);
		p[1] = static_cast<u8>(clamped.y);
		p[2] = static_cast<u8>(clamped.z);
		p[3] = static_cast<u8>(clamped.w);
	}
};

struct InputRGBA8Srgb
{
	static constexpr u32 bpp = 4;

	static float gamma_to_linear(float v)
	{
		if(v <= 0.04045f)
			return v * (1.0f / 12.92f);
		return std::pow((v + 0.055f) / (1.0f + 0.055f), 2.4f);
	}

	static float linear_to_gamma(float v)
	{
		if(v <= 0.0031308f)
			return 12.92f * v;
		return (1.0f + 0.055f) * std::pow(v, 1.0f / 2.4f) - 0.055f;
	}

	static vec4 gamma_to_linear(const vec4& v)
	{
		return vec4{gamma_to_linear(v.x), gamma_to_linear(v.y), gamma_to_linear(v.z), v.w};
	}

	static vec4 linear_to_gamma(const vec4& v)
	{
		return vec4{linear_to_gamma(v.x), linear_to_gamma(v.y), linear_to_gamma(v.z), v.w};
	}

	static vec4 sample(const std::vector<u8>& pixels, const subres_info& subres, u32 x, u32 y)
	{
		return gamma_to_linear(InputRGBA8Unorm::sample(pixels, subres, x, y));
	}

	static void write(std::vector<u8>& pixels, const subres_info& subres, u32 x, u32 y, const vec4& value)
	{
		InputRGBA8Unorm::write(pixels, subres, x, y, linear_to_gamma(value));
	}
};

struct InputRG8Unorm
{
	static constexpr u32 bpp = 2;

	static vec4 sample(const std::vector<u8>& pixels, const subres_info& subres, u32 x, u32 y)
	{
		const u8* p = pixels.data() + subres.byte_offset + (y * subres.width + x) * bpp;
		return vec4{static_cast<float>(p[0]), static_cast<float>(p[1]), 0.0f, 0.0f} * (1.0f / 255.0f);
	}

	static void write(std::vector<u8>& pixels, const subres_info& subres, u32 x, u32 y, const vec4& value)
	{
		const vec4 clamped = vec4::clamp(vec4::round(value * 255.0f), vec4{0.0f}, vec4{255.0f});
		u8* p = pixels.data() + subres.byte_offset + (y * subres.width + x) * bpp;
		p[0] = static_cast<u8>(clamped.x);
		p[1] = static_cast<u8>(clamped.y);
	}
};

template<typename Fmt>
void mipgen(std::vector<u8>& pixels, const std::vector<subres_info>& subres)
{
	for(u32 level = 1; level < subres.size(); level++)
	{
		const auto& src = subres[level - 1];
		const auto& dst = subres[level];

		const float rescale_w = static_cast<float>(src.width) / static_cast<float>(dst.width);
		const float rescale_h = static_cast<float>(src.height) / static_cast<float>(dst.height);

		const int max_x = static_cast<int>(src.width) - 1;
		const int max_y = static_cast<int>(src.height) - 1;

		for(u32 y = 0; y < dst.height; y++)
		{
			const float coord_y = (static_cast<float>(y) + 0.5f) * rescale_h - 0.5f;
			const float floor_y = std::floor(coord_y);
			const float fy = coord_y - floor_y;
			const int base_y = static_cast<int>(floor_y);

			for(u32 x = 0; x < dst.width; x++)
			{
				const float coord_x = (static_cast<float>(x) + 0.5f) * rescale_w - 0.5f;
				const float floor_x = std::floor(coord_x);
				const float fx = coord_x - floor_x;
				const int base_x = static_cast<int>(floor_x);

				auto clamp_x = [max_x](int v) -> u32 { return static_cast<u32>(std::clamp(v, 0, max_x)); };
				auto clamp_y = [max_y](int v) -> u32 { return static_cast<u32>(std::clamp(v, 0, max_y)); };

				const u32 x0 = clamp_x(base_x);
				const u32 x1 = clamp_x(base_x + 1);
				const u32 y0 = clamp_y(base_y);
				const u32 y1 = clamp_y(base_y + 1);

				const vec4 v0 = Fmt::sample(pixels, src, x0, y0);
				const vec4 v1 = Fmt::sample(pixels, src, x1, y0);
				const vec4 v2 = Fmt::sample(pixels, src, x0, y1);
				const vec4 v3 = Fmt::sample(pixels, src, x1, y1);

				const vec4 top = mix(v0, v1, fx);
				const vec4 bottom = mix(v2, v3, fx);
				Fmt::write(pixels, dst, x, y, mix(top, bottom, fy));
			}
		}
	}
}

}

bool build_texture_resource(const fastgltf::Asset& asset, const std::filesystem::path& base_dir, size_t image_index, texture_kind kind, std::vector<u8>& out, std::string& error)
{
	std::vector<u8> file_bytes;
	if(!load_image_bytes(asset, base_dir, image_index, file_bytes, error))
		return false;

	int w = 0;
	int h = 0;
	int original_channels = 0;
	if(!stbi_info_from_memory(file_bytes.data(), static_cast<int>(file_bytes.size()), &w, &h, &original_channels))
	{
		error = "failed to parse image header";
		return false;
	}

	int decoded_channels = 0;
	stbi_uc* decoded = stbi_load_from_memory(file_bytes.data(), static_cast<int>(file_bytes.size()), &w, &h, &decoded_channels, 4);
	if(!decoded || w <= 0 || h <= 0)
	{
		if(decoded)
			stbi_image_free(decoded);
		error = "failed to decode image pixels";
		return false;
	}

	const u32 kind_index = std::to_underlying(kind);
	const GPUFormat src_fmt = src_format_from_kind[kind_index];
	const GPUFormat dst_fmt = dst_format_from_kind[kind_index];
	const u32 bpp = (kind == texture_kind::normalmap) ? 2u : 4u;

	const u32 num_mips = get_mip_levels(static_cast<u32>(w), static_cast<u32>(h));
	std::vector<subres_info> src_subres(num_mips);
	std::vector<subres_info> dst_subres(num_mips);

	u32 sw = static_cast<u32>(w);
	u32 sh = static_cast<u32>(h);
	u32 src_acc = 0;
	u32 dst_acc = 0;

	for(u32 level = 0; level < num_mips; level++)
	{
		const u32 src_size = format_size(src_fmt, sw, sh);
		const u32 dst_size = format_size(dst_fmt, sw, sh);

		src_subres[level] = {sw, sh, level, 0u, src_acc, src_size};
		dst_subres[level] = {sw, sh, level, 0u, dst_acc, dst_size};

		src_acc += src_size;
		dst_acc += dst_size;

		if(level + 1 < num_mips)
		{
			sw = std::max(1u, sw / 2);
			sh = std::max(1u, sh / 2);
		}
	}

	std::vector<u8> src_pixels(src_acc, 0);
	const ImageChannel* channel_map = type_remaps[kind_index];

	for(int y = 0; y < h; y++)
	{
		for(int x = 0; x < w; x++)
		{
			const u8* src = decoded + (static_cast<size_t>(y) * w + x) * 4;
			u8* dst = src_pixels.data() + (static_cast<size_t>(y) * w + x) * bpp;
			u32 out_channel = 0;

			for(u32 c = 0; c < 4; c++)
			{
				const ImageChannel channel = channel_map[c];
				if(channel == ImageChannel::none)
					continue;

				dst[out_channel++] = src[static_cast<u32>(channel) - 1u];
			}
		}
	}

	stbi_image_free(decoded);

	switch(kind)
	{
	case texture_kind::albedo:
		mipgen<InputRGBA8Srgb>(src_pixels, src_subres);
		break;
	case texture_kind::mro:
		mipgen<InputRGBA8Unorm>(src_pixels, src_subres);
		break;
	case texture_kind::normalmap:
		mipgen<InputRG8Unorm>(src_pixels, src_subres);
		break;
	case texture_kind::emissive:
		mipgen<InputRGBA8Srgb>(src_pixels, src_subres);
		break;
	}

	std::vector<u8> encoded(dst_acc, 0);

	bc7_enc_settings bc7 = {};
	if(kind == texture_kind::albedo && original_channels == 4)
		GetProfile_alpha_fast(&bc7);
	else
		GetProfile_fast(&bc7);

	bc6h_enc_settings bc6h = {};
	GetProfile_bc6h_fast(&bc6h);

	std::vector<u8> padded;

	for(u32 level = 0; level < num_mips; level++)
	{
		const auto& src = src_subres[level];
		const auto& dst = dst_subres[level];

		const u32 pw = (src.width + 3u) & ~3u;
		const u32 ph = (src.height + 3u) & ~3u;

		rgba_surface surface{};
		surface.width = static_cast<int>(pw);
		surface.height = static_cast<int>(ph);
		surface.stride = static_cast<int>(pw * bpp);

		if(pw == src.width && ph == src.height)
		{
			surface.ptr = src_pixels.data() + src.byte_offset;
		}
		else
		{
			padded.assign(static_cast<size_t>(pw) * ph * bpp, 0);
			for(u32 y = 0; y < src.height; y++)
			{
				memcpy(
					padded.data() + static_cast<size_t>(y) * pw * bpp,
					src_pixels.data() + src.byte_offset + static_cast<size_t>(y) * src.width * bpp,
					static_cast<size_t>(src.width) * bpp);
			}
			surface.ptr = padded.data();
		}

		u8* dst_ptr = encoded.data() + dst.byte_offset;

		switch(dst_fmt)
		{
		case GPU_FORMAT_BC7_SRGB:
		case GPU_FORMAT_BC7_UNORM:
			CompressBlocksBC7(&surface, dst_ptr, &bc7);
			break;
		case GPU_FORMAT_BC5_UNORM:
			CompressBlocksBC5(&surface, dst_ptr);
			break;
		case GPU_FORMAT_BC6H_UFLOAT:
			CompressBlocksBC6H(&surface, dst_ptr, &bc6h);
			break;
		default:
			error = "unsupported destination texture format";
			return false;
		}
	}

	const format::texture_format wire_format = texture_format_from_gpu(dst_fmt);
	if(wire_format == format::texture_format::undefined)
	{
		error = "unsupported destination texture format";
		return false;
	}

	format::texture_meta meta{};
	meta.dimension = static_cast<u32>(format::texture_dimension::d2);
	meta.format = static_cast<u32>(wire_format);
	meta.width = static_cast<u32>(w);
	meta.height = static_cast<u32>(h);
	meta.depth = 1u;
	meta.mip_count = num_mips;
	meta.layer_count = 1u;
	meta.subresource_count = num_mips;

	std::vector<format::texture_subresource> subres_table(num_mips);
	for(u32 i = 0; i < num_mips; i++)
	{
		subres_table[i] =
		{
			.mip = dst_subres[i].level,
			.layer = 0u,
			.width = dst_subres[i].width,
			.height = dst_subres[i].height,
			.depth = 1u,
			.reserved = 0u,
			.offset = dst_subres[i].byte_offset,
			.size = dst_subres[i].size_bytes
		};
	}

	const format::resource_section_input sections[] =
	{
		{format::RESOURCE_SECTION_TEXTURE_META, 0u, bytes_of(&meta, 1)},
		{format::RESOURCE_SECTION_TEXTURE_SUBRESOURCES, 0u, bytes_of(subres_table.data(), subres_table.size())},
		{format::RESOURCE_SECTION_TEXTURE_DATA, 0u, {encoded.data(), encoded.size()}}
	};

	const char* write_error = nullptr;
	if(!format::write_resource(RESOURCE_TYPE_TEXTURE, format::texture_schema_version, sections, out, &write_error))
	{
		error = write_error ? write_error : "failed to write texture resource";
		return false;
	}

	return true;
}

}
