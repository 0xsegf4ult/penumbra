#include <penumbra/asset_baker/texture.hpp>

#include <penumbra/format/texture.h>
#include <penumbra/gpu.h>
#include <penumbra/math.h>
#include <penumbra/renderer_material.h>
#include <penumbra/resource.h>
#include <penumbra/resource_format.h>
#include <penumbra/base.h>
#include <penumbra/file.h>

#include <ispc_texcomp.h>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

namespace penumbra::asset_baker
{

namespace
{

void set_error(String* error, const char* message)
{
	if(error)
		*error = str_from_cstr(message);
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
	const u32 bw = u32_max((w + bd - 1) / bd, 1u);
	const u32 bh = u32_max((h + bd - 1) / bd, 1u);
	return bw * bh * gpu_format_blocksize(fmt);
}

template<typename T>
Slice<const u8> bytes_of(const T* data, usize count)
{
	return {reinterpret_cast<const u8*>(data), count * sizeof(T)};
}

struct InputRGBA8Unorm
{
	static constexpr u32 bpp = 4;

	static Vec4f sample(const u8* pixels, const subres_info& subres, u32 x, u32 y)
	{
		const u8* p = pixels + subres.byte_offset + (y * subres.width + x) * bpp;
		return Vec4f{static_cast<f32>(p[0]), static_cast<f32>(p[1]), static_cast<f32>(p[2]), static_cast<f32>(p[3])} * (1.0f / 255.0f);
	}

	static void write(u8* pixels, const subres_info& subres, u32 x, u32 y, Vec4f value)
	{
		const auto clamped = vec4f_clamp(vec4f_round(value * 255.0f), vec4f_zero(), Vec4f{255.0f, 255.0f, 255.0f, 255.0f});
		u8* p = pixels + subres.byte_offset + (y * subres.width + x) * bpp;
		p[0] = static_cast<u8>(clamped.x);
		p[1] = static_cast<u8>(clamped.y);
		p[2] = static_cast<u8>(clamped.z);
		p[3] = static_cast<u8>(clamped.w);
	}
};

struct InputRGBA8Srgb
{
	static constexpr u32 bpp = 4;

	static f32 gamma_to_linear(f32 v)
	{
		if(v <= 0.04045f)
			return v * (1.0f / 12.92f);
		return powf((v + 0.055f) / (1.0f + 0.055f), 2.4f);
	}

	static f32 linear_to_gamma(f32 v)
	{
		if(v <= 0.0031308f)
			return 12.92f * v;
		return (1.0f + 0.055f) * powf(v, 1.0f / 2.4f) - 0.055f;
	}

	static Vec4f gamma_to_linear(Vec4f v)
	{
		return Vec4f{gamma_to_linear(v.x), gamma_to_linear(v.y), gamma_to_linear(v.z), v.w};
	}

	static Vec4f linear_to_gamma(Vec4f v)
	{
		return Vec4f{linear_to_gamma(v.x), linear_to_gamma(v.y), linear_to_gamma(v.z), v.w};
	}

	static Vec4f sample(const u8* pixels, const subres_info& subres, u32 x, u32 y)
	{
		return gamma_to_linear(InputRGBA8Unorm::sample(pixels, subres, x, y));
	}

	static void write(u8* pixels, const subres_info& subres, u32 x, u32 y, Vec4f value)
	{
		InputRGBA8Unorm::write(pixels, subres, x, y, linear_to_gamma(value));
	}
};

struct InputRG8Unorm
{
	static constexpr u32 bpp = 2;

	static Vec4f sample(const u8* pixels, const subres_info& subres, u32 x, u32 y)
	{
		const u8* p = pixels + subres.byte_offset + (y * subres.width + x) * bpp;
		return Vec4f{static_cast<f32>(p[0]), static_cast<f32>(p[1]), 0.0f, 0.0f} * (1.0f / 255.0f);
	}

	static void write(u8* pixels, const subres_info& subres, u32 x, u32 y, Vec4f value)
	{
		const Vec4f clamped = vec4f_clamp(vec4f_round(value * 255.0f), vec4f_zero(), Vec4f{255.0f, 255.0f, 255.0f, 255.0f});
		u8* p = pixels + subres.byte_offset + (y * subres.width + x) * bpp;
		p[0] = static_cast<u8>(clamped.x);
		p[1] = static_cast<u8>(clamped.y);
	}
};

template<typename Fmt>
void mipgen(u8* pixels, const subres_info* subres, usize subres_count)
{
	for(u32 level = 1; level < subres_count; level++)
	{
		const auto& src = subres[level - 1];
		const auto& dst = subres[level];

		const f32 rescale_w = static_cast<f32>(src.width) / static_cast<f32>(dst.width);
		const f32 rescale_h = static_cast<f32>(src.height) / static_cast<f32>(dst.height);

		const s32 max_x = static_cast<s32>(src.width) - 1;
		const s32 max_y = static_cast<s32>(src.height) - 1;

		for(u32 y = 0; y < dst.height; y++)
		{
			const f32 coord_y = (static_cast<f32>(y) + 0.5f) * rescale_h - 0.5f;
			const f32 floor_y = floorf(coord_y);
			const f32 fy = coord_y - floor_y;
			const s32 base_y = static_cast<s32>(floor_y);

			for(u32 x = 0; x < dst.width; x++)
			{
				const f32 coord_x = (static_cast<f32>(x) + 0.5f) * rescale_w - 0.5f;
				const f32 floor_x = floorf(coord_x);
				const f32 fx = coord_x - floor_x;
				const s32 base_x = static_cast<s32>(floor_x);

				const u32 x0 = static_cast<u32>(s32_clamp(base_x, 0, max_x));
				const u32 x1 = static_cast<u32>(s32_clamp(base_x + 1, 0, max_x));
				const u32 y0 = static_cast<u32>(s32_clamp(base_y, 0, max_y));
				const u32 y1 = static_cast<u32>(s32_clamp(base_y + 1, 0, max_y));

				const Vec4f v0 = Fmt::sample(pixels, src, x0, y0);
				const Vec4f v1 = Fmt::sample(pixels, src, x1, y0);
				const Vec4f v2 = Fmt::sample(pixels, src, x0, y1);
				const Vec4f v3 = Fmt::sample(pixels, src, x1, y1);

				const Vec4f top = vec4f_lerp(v0, v1, fx);
				const Vec4f bottom = vec4f_lerp(v2, v3, fx);
				Fmt::write(pixels, dst, x, y, vec4f_lerp(top, bottom, fy));
			}
		}
	}
}

}

bool build_texture_resource_from_image(
	Arena* arena,
	Slice<const u8> file_bytes,
	texture_kind kind,
	Slice<u8>* out,
	String* error)
{
	if(file_bytes.len == 0 || file_bytes.len > INT32_MAX)
	{
		set_error(error, "invalid image data size");
		return false;
	}

	s32 w = 0;
	s32 h = 0;
	s32 original_channels = 0;
	if(!stbi_info_from_memory(file_bytes.data, static_cast<s32>(file_bytes.len), &w, &h, &original_channels))
	{
		set_error(error, "failed to parse image header");
		return false;
	}

	s32 decoded_channels = 0;
	stbi_uc* decoded = stbi_load_from_memory(file_bytes.data, static_cast<s32>(file_bytes.len), &w, &h, &decoded_channels, 4);
	if(!decoded || w <= 0 || h <= 0)
	{
		if(decoded)
			stbi_image_free(decoded);
		set_error(error, "failed to decode image pixels");
		return false;
	}

	const Slice<const u8> pixels{
		reinterpret_cast<const u8*>(decoded),
		static_cast<usize>(w) * static_cast<usize>(h) * 4u
	};

	const bool ok = build_texture_resource_from_pixels(
		arena,
		static_cast<u32>(w),
		static_cast<u32>(h),
		pixels,
		static_cast<u32>(original_channels),
		kind,
		out,
		error);

	stbi_image_free(decoded);
	return ok;
}

bool build_texture_resource_from_pixels(
	Arena* arena,
	u32 width,
	u32 height,
	Slice<const u8> rgba8_pixels,
	u32 original_channels,
	texture_kind kind,
	Slice<u8>* out,
	String* error)
{
	if(width == 0 || height == 0)
	{
		set_error(error, "texture dimensions must be non-zero");
		return false;
	}

	const usize pixel_count = static_cast<usize>(width) * static_cast<usize>(height);
	if(pixel_count / width != height || rgba8_pixels.len != pixel_count * 4u)
	{
		set_error(error, "pixel buffer size does not match texture dimensions");
		return false;
	}

	const u32 kind_index = static_cast<u32>(kind);
	constexpr usize format_count = sizeof(src_format_from_kind) / sizeof(src_format_from_kind[0]);
	if(kind_index >= format_count)
	{
		set_error(error, "unsupported texture kind");
		return false;
	}

	const GPUFormat src_fmt = src_format_from_kind[kind_index];
	const GPUFormat dst_fmt = dst_format_from_kind[kind_index];
	const u32 bpp = (kind == texture_kind::normalmap) ? 2u : 4u;

	const u32 num_mips = texture_mip_levels(width, height);
	subres_info* src_subres = arena_push<subres_info>(arena, num_mips);
	subres_info* dst_subres = arena_push<subres_info>(arena, num_mips);

	u32 sw = width;
	u32 sh = height;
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
			sw = u32_max(1u, sw / 2);
			sh = u32_max(1u, sh / 2);
		}
	}

	u8* src_pixels = arena_push<u8>(arena, src_acc);
	const ImageChannel* channel_map = type_remaps[kind_index];

	for(u32 y = 0; y < height; y++)
	{
		for(u32 x = 0; x < width; x++)
		{
			const u8* src = rgba8_pixels.data + (static_cast<usize>(y) * width + x) * 4;
			u8* dst = src_pixels + (static_cast<usize>(y) * width + x) * bpp;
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

	switch(kind)
	{
	case texture_kind::albedo:
		mipgen<InputRGBA8Srgb>(src_pixels, src_subres, num_mips);
		break;
	case texture_kind::mro:
		mipgen<InputRGBA8Unorm>(src_pixels, src_subres, num_mips);
		break;
	case texture_kind::normalmap:
		mipgen<InputRG8Unorm>(src_pixels, src_subres, num_mips);
		break;
	case texture_kind::emissive:
		mipgen<InputRGBA8Srgb>(src_pixels, src_subres, num_mips);
		break;
	}

	u8* encoded = arena_push<u8>(arena, dst_acc);
	const usize pad_mark = arena->pos;

	bc7_enc_settings bc7 = {};
	if(kind == texture_kind::albedo && original_channels == 4)
		GetProfile_alpha_fast(&bc7);
	else
		GetProfile_fast(&bc7);

	bc6h_enc_settings bc6h = {};
	GetProfile_bc6h_fast(&bc6h);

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

		arena->pos = pad_mark;

		if(pw == src.width && ph == src.height)
		{
			surface.ptr = src_pixels + src.byte_offset;
		}
		else
		{
			u8* padded = arena_push<u8>(arena, static_cast<usize>(pw) * ph * bpp);
			for(u32 y = 0; y < src.height; y++)
			{
				memcpy(
					padded + static_cast<usize>(y) * pw * bpp,
					src_pixels + src.byte_offset + static_cast<usize>(y) * src.width * bpp,
					static_cast<usize>(src.width) * bpp);
			}
			surface.ptr = padded;
		}

		u8* dst_ptr = encoded + dst.byte_offset;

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
			set_error(error, "unsupported destination texture format");
			return false;
		}
	}

	format::texture_subresource* subres_table = arena_push<format::texture_subresource>(arena, num_mips);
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

	const texture_data_desc desc
	{
		.format = dst_fmt,
		.dimension = format::texture_dimension::d2,
		.width = width,
		.height = height,
		.depth = 1u,
		.mip_count = num_mips,
		.layer_count = 1u,
		.data = {encoded, dst_acc},
		.subresources = {subres_table, num_mips}
	};

	return build_texture_resource(arena, desc, out, error);
}

bool build_texture_resource(
	Arena* arena,
	const texture_data_desc& desc,
	Slice<u8>* out,
	String* error)
{
	const format::texture_format wire_format = texture_format_from_gpu(desc.format);
	if(wire_format == format::texture_format::undefined)
	{
		set_error(error, "unsupported destination texture format");
		return false;
	}

	if(desc.subresources.len == 0)
	{
		set_error(error, "texture has no subresources");
		return false;
	}

	if(desc.subresources.len > UINT32_MAX)
	{
		set_error(error, "texture has too many subresources");
		return false;
	}

	format::texture_meta meta{};
	meta.dimension = static_cast<u32>(desc.dimension);
	meta.format = static_cast<u32>(wire_format);
	meta.width = desc.width;
	meta.height = desc.height;
	meta.depth = desc.depth;
	meta.mip_count = desc.mip_count;
	meta.layer_count = desc.layer_count;
	meta.subresource_count = static_cast<u32>(desc.subresources.len);

	const format::resource_section_input sections[] =
	{
		{format::RESOURCE_SECTION_TEXTURE_META, 0u, bytes_of(&meta, 1)},
		{format::RESOURCE_SECTION_TEXTURE_SUBRESOURCES, 0u, bytes_of(desc.subresources.data, desc.subresources.len)},
		{format::RESOURCE_SECTION_TEXTURE_DATA, 0u, desc.data}
	};

	if(!format::write_resource(
		RESOURCE_TYPE_TEXTURE,
		format::texture_schema_version,
		sections,
		arena,
		out,
		error))
	{
		if(error && error->len == 0)
			set_error(error, "failed to write texture resource");
		return false;
	}

	return true;
}

bool write_texture_asset(
	Arena* arena,
	String path,
	const texture_data_desc& desc,
	String* error)
{
	Slice<u8> bytes{};
	if(!build_texture_resource(arena, desc, &bytes, error))
		return false;

	return file_write_all(path, bytes, error);
}

}
