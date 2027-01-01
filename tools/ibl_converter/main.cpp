#include <penumbra/asset_baker/texture.hpp>
#include <penumbra/base.h>
#include <penumbra/resource.h>
#include <penumbra/resource_format.h>
#include <penumbra/format/texture.h>
#include <penumbra/renderer_material.h>
#include <penumbra/gpu.h>
#include <penumbra/math.h>

#include <stb_image.h>

#include <ispc_texcomp.h>

#include <stdio.h>

namespace penumbra
{
	Vec3f cubemap_face_dir(s32 face, f32 u, f32 v)
	{
		switch(face)
		{
			case 0: return vec3f_normalize(Vec3f{ 1.0f,   -v,   -u}); // +X
			case 1: return vec3f_normalize(Vec3f{-1.0f,   -v,    u}); // -X
			case 2: return vec3f_normalize(Vec3f{   u, 1.0f,    v}); // +Y
			case 3: return vec3f_normalize(Vec3f{   u,-1.0f,   -v}); // -Y
			case 4: return vec3f_normalize(Vec3f{   u,   -v,  1.0f}); // +Z
			case 5: return vec3f_normalize(Vec3f{  -u,   -v, -1.0f}); // -Z
		}
		return Vec3f{0.0f, 0.0f, 1.0f};
	}

	Vec3f sample_equirectangular(const float* hdr_data, int width, int height, Vec3f dir)
	{
		f32 phi = atan2f(dir.z, dir.x);
		f32 theta = asinf(f32_clamp(dir.y, -1.0f, 1.0f));

		f32 u = (phi + PI) / (2.0f * PI);
		f32 v = (theta + PI * 0.5f) / PI;
		v = 1.0f - v; // invert v for stbi top-left origin

		s32 x = s32_clamp(static_cast<s32>(u * width), 0, width - 1);
		s32 y = s32_clamp(static_cast<s32>(v * height), 0, height - 1);

		s32 idx = (y * width + x) * 4;
		return Vec3f{hdr_data[idx], hdr_data[idx + 1], hdr_data[idx + 2]};
	}

	Vec2f hammersley(u32 i, u32 N)
	{
		u32 bits = i;
		bits = (bits << 16u) | (bits >> 16u);
		bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
		bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
		bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
		bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
		f32 rdi = static_cast<f32>(bits) * 2.3283064365386963e-10f;
		return Vec2f{static_cast<f32>(i) / static_cast<f32>(N), rdi};
	}

	Vec3f importance_sample_ggx(Vec2f Xi, f32 roughness, Vec3f normal)
	{
		f32 a = roughness * roughness;
		f32 phi = 2.0f * PI * Xi.x;
		f32 cosTheta = sqrtf((1.0f - Xi.y) / (1.0f + (a * a - 1.0f) * Xi.y));
		f32 sinTheta = sqrtf(f32_max(0.0f, 1.0f - cosTheta * cosTheta));

		Vec3f h;
		h.x = sinTheta * cosf(phi);
		h.y = sinTheta * sinf(phi);
		h.z = cosTheta;

		Vec3f up = f32_abs(normal.z) < 0.999f ? Vec3f{0.0f, 0.0f, 1.0f} : Vec3f{1.0f, 0.0f, 0.0f};
		Vec3f tangentX = vec3f_normalize(vec3f_cross(up, normal));
		Vec3f tangentY = vec3f_cross(normal, tangentX);

		return vec3f_normalize(tangentX * h.x + tangentY * h.y + normal * h.z);
	}

	static u16 float_to_half(f32 value) 
	{
	    	if (!(value > 0.0f)) return 0x0000; // catches NaN and <= 0.0f
	    	if (value >= 65504.0f) return 0x7BFF; // max finite positive FP16

	    	u32 f;
	    	memcpy(&f, &value, sizeof(f));

	    	u32 exp  = (f >> 23) & 0xFF;
	    	u32 mant = f & 0x007FFFFF;

	    	// Subnormal half-float (< 2^-14, exponent < 113)
	    	if (exp < 113) 
	    	{
			mant |= 0x00800000;
			u32 shift = 113 - exp;
			// Round to nearest even
			u32 round_bit = 1u << (shift + 12);
			u32 half_mant = mant >> (shift + 13);
			if ((mant & (round_bit - 1)) > 0 || (half_mant & 1)) 
			{
		    		if (mant & round_bit) half_mant++;
			}
			return static_cast<u16>(half_mant);
	    	}

	    	// Normal half-float
	    	u32 half_exp  = exp - 112;
	    	u32 half_mant = mant >> 13;
		// Round to nearest even
		if ((mant & 0x1FFF) > 0x1000 || ((mant & 0x1FFF) == 0x1000 && (half_mant & 1))) 
		{
		    	half_mant++;
			if (half_mant == 0x400) 
			{
				half_mant = 0;
		    		half_exp++;
			}
        	}
	    
		return static_cast<u16>((half_exp << 10) | half_mant);
	}
}

int main(int argc, char* argv[])
{
	using namespace penumbra;

	if(argc < 2)
	{
		printf("Usage: ibl_converter <path_to_hdr> [output_prefix]\n");
		return 1;
	}

	const String hdr_string = str_from_cstr(argv[1]);
	String prefix;
	if(argc > 2)
	{
		prefix = str_from_cstr(argv[2]);
	}
	else
	{
		usize slash = STR_NPOS;
		for(usize i = 0; i < hdr_string.len; i++)
		{
			if(hdr_string.data[i] == '/')
				slash = i;
		}
		const usize start = slash == STR_NPOS ? 0 : slash + 1;
		usize dot = STR_NPOS;
		for(usize i = start; i < hdr_string.len; i++)
		{
			if(hdr_string.data[i] == '.')
				dot = i;
		}
		const usize end = dot == STR_NPOS ? hdr_string.len : dot;
		prefix = str_substr(hdr_string, start, end - start);
	}

	int width = 0, height = 0, channels = 0;
	f32* hdr_data = stbi_loadf(argv[1], &width, &height, &channels, 4);
	if(!hdr_data)
	{
		fprintf(stderr, "Failed to load HDR image: " STR_PRI "\n", STR_FMT(hdr_string));
		return 1;
	}

	printf("Loaded HDR: %dx%d, channels=%d\n", width, height, channels);

	Arena arena{};
	arena_init(&arena, "ibl_converter", 64u * 1024u * 1024u);

	GPUFormat dst_fmt = GPU_FORMAT_BC6H_UFLOAT;
	bc6h_enc_settings bc6h = {};
	GetProfile_bc6h_fast(&bc6h);

	auto write_texture = [&](String filepath,
	                         format::texture_dimension dimension,
	                         u32 out_width,
	                         u32 out_height,
	                         u32 depth,
	                         u32 mip_count,
	                         u32 layer_count,
	                         Slice<const u8> encoded_data,
	                         Slice<const format::texture_subresource> subres_desc)
	{
		const asset_baker::texture_data_desc desc
		{
			.format = dst_fmt,
			.dimension = dimension,
			.width = out_width,
			.height = out_height,
			.depth = depth,
			.mip_count = mip_count,
			.layer_count = layer_count,
			.data = encoded_data,
			.subresources = subres_desc
		};

		String error{};
		if(!asset_baker::write_texture_asset(&arena, filepath, desc, &error))
			fprintf(stderr, "Failed to write texture asset " STR_PRI ": " STR_PRI "\n", STR_FMT(filepath), STR_FMT(error));
	};

	u16* face_floats = arena_push<u16>(&arena, 512u * 512u * 4u);

	// ==========================================
	// 1. Env Map (Skybox Cubemap) - hdriname_env
	// ==========================================
	u32 env_res = 512;
	u32 env_mips = asset_baker::texture_mip_levels(env_res, env_res);
	printf("Generating Env Map (%ux%u, mips=%u)...\n", env_res, env_res, env_mips);

	Array<format::texture_subresource> env_subres = array_init<format::texture_subresource>(&arena, env_mips * 6u);
	Array<u8> env_pixels_all = array_init<u8>(&arena, 2u * 1024u * 1024u);
	u32 env_data_offset = 0;

	for(u32 level = 0; level < env_mips; level++)
	{
		u32 cur_res = u32_max(4u, env_res >> level);
		for(u32 layer = 0; layer < 6; layer++)
		{
			for(u32 y = 0; y < cur_res; y++)
			{
				f32 v = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(cur_res) * 2.0f - 1.0f;
				for(u32 x = 0; x < cur_res; x++)
				{
					f32 u = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(cur_res) * 2.0f - 1.0f;
					Vec3f dir = cubemap_face_dir(layer, u, v);
					Vec3f rgb = sample_equirectangular(hdr_data, width, height, dir);
					usize idx = (static_cast<usize>(y) * cur_res + x) * 4;
					face_floats[idx + 0] = float_to_half(rgb.x);
					face_floats[idx + 1] = float_to_half(rgb.y);
					face_floats[idx + 2] = float_to_half(rgb.z);
					face_floats[idx + 3] = 0x3c00;
				}
			}

			rgba_surface surface{};
			surface.width = static_cast<s32>(cur_res);
			surface.height = static_cast<s32>(cur_res);
			surface.stride = surface.width * 8;
			surface.ptr = reinterpret_cast<u8*>(face_floats);

			u32 size_bytes = gpu_format_size(dst_fmt, cur_res, cur_res, 1u);
			format::texture_subresource sub{};
			sub.mip = level;
			sub.layer = layer;
			sub.width = cur_res;
			sub.height = cur_res;
			sub.depth = 1u;
			sub.reserved = 0u;
			sub.offset = env_data_offset;
			sub.size = size_bytes;
			array_push(&env_subres, sub);

			u8* dst = array_push_uninit(&env_pixels_all, size_bytes);
			CompressBlocksBC6H(&surface, dst, &bc6h);
			env_data_offset += size_bytes;
		}
	}

	String env_out = str_pushf(&arena, STR_PRI "_env", STR_FMT(prefix));
	write_texture(env_out, format::texture_dimension::cube, env_res, env_res, 1u, env_mips, 6u,
		{env_pixels_all.data, env_pixels_all.len}, {env_subres.data, env_subres.len});
	printf("Wrote " STR_PRI "\n", STR_FMT(env_out));

	// ==========================================
	// 2. Diffuse Irradiance Cubemap - hdriname_irr
	// ==========================================
	u32 irr_res = 32;
	printf("Generating Diffuse Irradiance Map (%ux%u)...\n", irr_res, irr_res);

	Array<format::texture_subresource> irr_subres = array_init<format::texture_subresource>(&arena, 6u);
	Array<u8> irr_pixels_all = array_init<u8>(&arena, 6u * 4096u);
	u32 irr_data_offset = 0;

	for(u32 layer = 0; layer < 6; layer++)
	{
		for(u32 y = 0; y < irr_res; y++)
		{
			f32 v = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(irr_res) * 2.0f - 1.0f;
			for(u32 x = 0; x < irr_res; x++)
			{
				f32 u = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(irr_res) * 2.0f - 1.0f;
				Vec3f normal = cubemap_face_dir(layer, u, v);

				Vec3f irradiance{0.0f, 0.0f, 0.0f};

				Vec3f up = f32_abs(normal.z) < 0.999f ? Vec3f{0.0f, 0.0f, 1.0f} : Vec3f{1.0f, 0.0f, 0.0f};
				Vec3f right = vec3f_normalize(vec3f_cross(up, normal));
				up = vec3f_cross(normal, right);

				f32 sample_delta = 0.05f;
				f32 nr_samples = 0.0f;

				for(f32 phi = 0.0f; phi < 2.0f * PI; phi += sample_delta)
				{
					for(f32 theta = 0.0f; theta < 0.5f * PI; theta += sample_delta)
					{
						Vec3f tangent_sample = {
							sinf(theta) * cosf(phi),
							sinf(theta) * sinf(phi),
							cosf(theta)
						};
						Vec3f sample_dir = right * tangent_sample.x + up * tangent_sample.y + normal * tangent_sample.z;

						Vec3f sample_color = sample_equirectangular(hdr_data, width, height, vec3f_normalize(sample_dir));
						irradiance = irradiance + sample_color * cosf(theta) * sinf(theta);
						nr_samples += 1.0f;
					}
				}
				irradiance = irradiance * (PI * 0.5f / nr_samples);

				usize idx = (static_cast<usize>(y) * irr_res + x) * 4;
				face_floats[idx + 0] = float_to_half(irradiance.x);
				face_floats[idx + 1] = float_to_half(irradiance.y);
				face_floats[idx + 2] = float_to_half(irradiance.z);
				face_floats[idx + 3] = 0x3c00;
			}
		}

		rgba_surface surface{};
		surface.width = static_cast<s32>(irr_res);
		surface.height = static_cast<s32>(irr_res);
		surface.stride = surface.width * 8;
		surface.ptr = reinterpret_cast<u8*>(face_floats);

		u32 size_bytes = gpu_format_size(dst_fmt, irr_res, irr_res, 1u);
		format::texture_subresource sub{};
		sub.mip = 0u;
		sub.layer = layer;
		sub.width = irr_res;
		sub.height = irr_res;
		sub.depth = 1u;
		sub.reserved = 0u;
		sub.offset = irr_data_offset;
		sub.size = size_bytes;
		array_push(&irr_subres, sub);

		u8* dst = array_push_uninit(&irr_pixels_all, size_bytes);
		CompressBlocksBC6H(&surface, dst, &bc6h);
		irr_data_offset += size_bytes;
	}

	String irr_out = str_pushf(&arena, STR_PRI "_irr", STR_FMT(prefix));
	write_texture(irr_out, format::texture_dimension::cube, irr_res, irr_res, 1u, 1u, 6u,
		{irr_pixels_all.data, irr_pixels_all.len}, {irr_subres.data, irr_subres.len});
	printf("Wrote " STR_PRI "\n", STR_FMT(irr_out));

	// ==========================================
	// 3. Specular Prefiltered Cubemap - hdriname_spec
	// ==========================================
	u32 spec_res = 128;
	u32 spec_mips = asset_baker::texture_mip_levels(spec_res, spec_res);
	printf("Generating Specular Prefiltered Map (%ux%u, mips=%u)...\n", spec_res, spec_res, spec_mips);

	Array<format::texture_subresource> spec_subres = array_init<format::texture_subresource>(&arena, spec_mips * 6u);
	Array<u8> spec_pixels_all = array_init<u8>(&arena, 512u * 1024u);
	u32 spec_data_offset = 0;

	for(u32 level = 0; level < spec_mips; level++)
	{
		u32 cur_res = u32_max(4u, spec_res >> level);
		f32 roughness = static_cast<f32>(level) / static_cast<f32>(spec_mips - 1);

		for(u32 layer = 0; layer < 6; layer++)
		{
			const u32 SAMPLE_COUNT = 256;

			for(u32 y = 0; y < cur_res; y++)
			{
				f32 v = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(cur_res) * 2.0f - 1.0f;
				for(u32 x = 0; x < cur_res; x++)
				{
					f32 u = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(cur_res) * 2.0f - 1.0f;
					Vec3f N = cubemap_face_dir(layer, u, v);
					Vec3f R = N;
					Vec3f V = R;

					Vec3f prefiltered_color{0.0f, 0.0f, 0.0f};
					f32 total_weight = 0.0f;

					for(u32 i = 0; i < SAMPLE_COUNT; i++)
					{
						Vec2f Xi = hammersley(i, SAMPLE_COUNT);
						Vec3f H = importance_sample_ggx(Xi, roughness, N);
						Vec3f L = vec3f_normalize(H * (2.0f * vec3f_dot(V, H)) - V);

						f32 dotNL = f32_max(vec3f_dot(N, L), 0.0f);
						if(dotNL > 0.0f)
						{
							Vec3f sample_color = sample_equirectangular(hdr_data, width, height, L);
							prefiltered_color = prefiltered_color + sample_color * dotNL;
							total_weight += dotNL;
						}
					}

					if(total_weight > 0.0f)
					{
						prefiltered_color = prefiltered_color / total_weight;
					}

					usize idx = (static_cast<usize>(y) * cur_res + x) * 4;
					face_floats[idx + 0] = float_to_half(prefiltered_color.x);
					face_floats[idx + 1] = float_to_half(prefiltered_color.y);
					face_floats[idx + 2] = float_to_half(prefiltered_color.z);
					face_floats[idx + 3] = 0x3c00;
				}
			}

			rgba_surface surface{};
			surface.width = static_cast<s32>(cur_res);
			surface.height = static_cast<s32>(cur_res);
			surface.stride = surface.width * 8;
			surface.ptr = reinterpret_cast<u8*>(face_floats);

			u32 size_bytes = gpu_format_size(dst_fmt, cur_res, cur_res, 1u);
			format::texture_subresource sub{};
			sub.mip = level;
			sub.layer = static_cast<u32>(layer);
			sub.width = cur_res;
			sub.height = cur_res;
			sub.depth = 1u;
			sub.reserved = 0u;
			sub.offset = spec_data_offset;
			sub.size = size_bytes;
			array_push(&spec_subres, sub);

			u8* dst = array_push_uninit(&spec_pixels_all, size_bytes);
			CompressBlocksBC6H(&surface, dst, &bc6h);
			spec_data_offset += size_bytes;
		}
	}

	String spec_out = str_pushf(&arena, STR_PRI "_spec", STR_FMT(prefix));
	write_texture(spec_out, format::texture_dimension::cube, spec_res, spec_res, 1u, spec_mips, 6u,
		{spec_pixels_all.data, spec_pixels_all.len}, {spec_subres.data, spec_subres.len});
	printf("Wrote " STR_PRI "\n", STR_FMT(spec_out));

	stbi_image_free(hdr_data);
	arena_free(&arena);
	printf("All IBL cubemaps successfully generated and exported!\n");
	return 0;
}
