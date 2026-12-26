#include <penumbra/types.hpp>
#include <penumbra/resource.hpp>
#include <penumbra/resource_format.hpp>
#include <penumbra/format/texture.hpp>
#include <penumbra/renderer_material.hpp>
#include <penumbra/gpu.hpp>
#include <penumbra/math/vector.hpp>
#include <penumbra/math/utility.hpp>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include <ispc_texcomp.h>

#include <iostream>
#include <fstream>
#include <vector>
#include <cmath>
#include <cstring>
#include <string>
#include <filesystem>
#include <span>
#include <algorithm>

namespace fs = std::filesystem;

namespace penumbra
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

	constexpr float PI = 3.14159265358979323846f;

	vec3 cubemap_face_dir(int face, float u, float v)
	{
		switch(face)
		{
			case 0: return vec3::normalize(vec3{ 1.0f,   -v,   -u}); // +X
			case 1: return vec3::normalize(vec3{-1.0f,   -v,    u}); // -X
			case 2: return vec3::normalize(vec3{   u, 1.0f,    v}); // +Y
			case 3: return vec3::normalize(vec3{   u,-1.0f,   -v}); // -Y
			case 4: return vec3::normalize(vec3{   u,   -v,  1.0f}); // +Z
			case 5: return vec3::normalize(vec3{  -u,   -v, -1.0f}); // -Z
		}
		return vec3{0.0f, 0.0f, 1.0f};
	}

	vec3 sample_equirectangular(const float* hdr_data, int width, int height, const vec3& dir)
	{
		float phi = std::atan2(dir.z, dir.x);
		float theta = std::asin(std::clamp(dir.y, -1.0f, 1.0f));

		float u = (phi + PI) / (2.0f * PI);
		float v = (theta + PI * 0.5f) / PI;
		v = 1.0f - v; // invert v for stbi top-left origin

		int x = std::clamp(static_cast<int>(u * width), 0, width - 1);
		int y = std::clamp(static_cast<int>(v * height), 0, height - 1);

		int idx = (y * width + x) * 4;
		return vec3{hdr_data[idx], hdr_data[idx + 1], hdr_data[idx + 2]};
	}

	vec2 hammersley(uint32_t i, uint32_t N)
	{
		uint32_t bits = i;
		bits = (bits << 16u) | (bits >> 16u);
		bits = ((bits & 0x55555555u) << 1u) | ((bits & 0xAAAAAAAAu) >> 1u);
		bits = ((bits & 0x33333333u) << 2u) | ((bits & 0xCCCCCCCCu) >> 2u);
		bits = ((bits & 0x0F0F0F0Fu) << 4u) | ((bits & 0xF0F0F0F0u) >> 4u);
		bits = ((bits & 0x00FF00FFu) << 8u) | ((bits & 0xFF00FF00u) >> 8u);
		float rdi = static_cast<float>(bits) * 2.3283064365386963e-10f;
		return vec2{static_cast<float>(i) / static_cast<float>(N), rdi};
	}

	vec3 importance_sample_ggx(vec2 Xi, float roughness, const vec3& normal)
	{
		float a = roughness * roughness;
		float phi = 2.0f * PI * Xi.x;
		float cosTheta = std::sqrt((1.0f - Xi.y) / (1.0f + (a * a - 1.0f) * Xi.y));
		float sinTheta = std::sqrt(std::max(0.0f, 1.0f - cosTheta * cosTheta));

		vec3 h;
		h.x = sinTheta * std::cos(phi);
		h.y = sinTheta * std::sin(phi);
		h.z = cosTheta;

		vec3 up = std::abs(normal.z) < 0.999f ? vec3{0.0f, 0.0f, 1.0f} : vec3{1.0f, 0.0f, 0.0f};
		vec3 tangentX = vec3::normalize(vec3::cross(up, normal));
		vec3 tangentY = vec3::cross(normal, tangentX);

		return vec3::normalize(tangentX * h.x + tangentY * h.y + normal * h.z);
	}

	void write_texture_asset(
		const std::string& filepath,
		GPUFormat format,
		format::texture_dimension dimension,
		u32 width,
		u32 height,
		u32 depth,
		u32 mip_count,
		u32 layer_count,
		const std::vector<u8>& encoded_data,
		const std::vector<format::texture_subresource>& subres_desc)
	{
		const format::texture_format wire_format = texture_format_from_gpu(format);
		if(wire_format == format::texture_format::undefined)
		{
			std::cerr << "Unsupported texture format for " << filepath << std::endl;
			return;
		}

		format::texture_meta meta{};
		meta.dimension = static_cast<u32>(dimension);
		meta.format = static_cast<u32>(wire_format);
		meta.width = width;
		meta.height = height;
		meta.depth = depth;
		meta.mip_count = mip_count;
		meta.layer_count = layer_count;
		meta.subresource_count = static_cast<u32>(subres_desc.size());

		const format::resource_section_input sections[] =
		{
			{format::RESOURCE_SECTION_TEXTURE_META, 0u, std::span<const u8>{reinterpret_cast<const u8*>(&meta), sizeof(meta)}},
			{format::RESOURCE_SECTION_TEXTURE_SUBRESOURCES, 0u, std::span<const u8>{reinterpret_cast<const u8*>(subres_desc.data()), subres_desc.size() * sizeof(format::texture_subresource)}},
			{format::RESOURCE_SECTION_TEXTURE_DATA, 0u, std::span<const u8>{encoded_data.data(), encoded_data.size()}}
		};

		std::vector<u8> bytes;
		const char* error = nullptr;
		if(!format::write_resource(RESOURCE_TYPE_TEXTURE, format::texture_schema_version, sections, bytes, &error))
		{
			std::cerr << "Failed to write texture asset " << filepath << ": "
			          << (error ? error : "unknown error") << std::endl;
			return;
		}

		std::ofstream out(filepath, std::ios::binary);
		if(!out)
		{
			std::cerr << "Failed to open " << filepath << " for writing" << std::endl;
			return;
		}

		out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
		if(!out)
			std::cerr << "Failed to write " << filepath << std::endl;
	}

	static u16 float_to_half(float value) 
	{
	    	if (!(value > 0.0f)) return 0x0000; // catches NaN and <= 0.0f
	    	if (value >= 65504.0f) return 0x7BFF; // max finite positive FP16

	    	u32 f;
	    	std::memcpy(&f, &value, sizeof(f));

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
		std::cout << "Usage: ibl_converter <path_to_hdr> [output_prefix]" << std::endl;
		return 1;
	}

	std::string hdr_path = argv[1];
	fs::path p(hdr_path);
	std::string prefix = (argc > 2) ? argv[2] : p.stem().string();

	int width, height, channels;
	float* hdr_data = stbi_loadf(hdr_path.c_str(), &width, &height, &channels, 4);
	if(!hdr_data)
	{
		std::cerr << "Failed to load HDR image: " << hdr_path << std::endl;
		return 1;
	}

	std::cout << "Loaded HDR: " << width << "x" << height << ", channels=" << channels << std::endl;

	GPUFormat dst_fmt = GPU_FORMAT_BC6H_UFLOAT;
	bc6h_enc_settings bc6h;
	GetProfile_bc6h_fast(&bc6h);

	// ==========================================
	// 1. Env Map (Skybox Cubemap) - hdriname_env
	// ==========================================
	u32 env_res = 512;
	u32 env_mips = get_mip_levels(env_res, env_res);
	std::cout << "Generating Env Map (" << env_res << "x" << env_res << ", mips=" << env_mips << ")..." << std::endl;

	std::vector<format::texture_subresource> env_subres;
	std::vector<u8> env_pixels_all;
	u32 env_data_offset = 0;

	for(u32 level = 0; level < env_mips; level++)
	{
		u32 cur_res = std::max(4u, env_res >> level);
		for(u32 layer = 0; layer < 6; layer++)
		{
			std::vector<u16> face_floats(cur_res * cur_res * 4);
			for(u32 y = 0; y < cur_res; y++)
			{
				float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(cur_res) * 2.0f - 1.0f;
				for(u32 x = 0; x < cur_res; x++)
				{
					float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(cur_res) * 2.0f - 1.0f;
					vec3 dir = cubemap_face_dir(layer, u, v);
					vec3 rgb = sample_equirectangular(hdr_data, width, height, dir);
					int idx = (y * cur_res + x) * 4;
					face_floats[idx + 0] = float_to_half(rgb.x);
					face_floats[idx + 1] = float_to_half(rgb.y);
					face_floats[idx + 2] = float_to_half(rgb.z);
					face_floats[idx + 3] = 0x3c00;
				}
			}

			rgba_surface surface{};
			surface.width = static_cast<int32_t>(cur_res);
			surface.height = static_cast<int32_t>(cur_res);
			surface.stride = surface.width * 8;
			surface.ptr = reinterpret_cast<u8*>(face_floats.data());

			u32 size_bytes = gpu_format_size(dst_fmt, cur_res, cur_res, 1u);
			env_subres.push_back(format::texture_subresource{
				.mip = level,
				.layer = layer,
				.width = cur_res,
				.height = cur_res,
				.depth = 1u,
				.reserved = 0u,
				.offset = env_data_offset,
				.size = size_bytes
			});

			size_t old_size = env_pixels_all.size();
			env_pixels_all.resize(old_size + size_bytes);
			CompressBlocksBC6H(&surface, env_pixels_all.data() + env_data_offset, &bc6h);
			env_data_offset += size_bytes;
		}
	}

	std::string env_out = prefix + "_env";
	write_texture_asset(env_out, dst_fmt, format::texture_dimension::cube, env_res, env_res, 1u, env_mips, 6u, env_pixels_all, env_subres);
	std::cout << "Wrote " << env_out << std::endl;

	// ==========================================
	// 2. Diffuse Irradiance Cubemap - hdriname_irr
	// ==========================================
	u32 irr_res = 32;
	std::cout << "Generating Diffuse Irradiance Map (" << irr_res << "x" << irr_res << ")..." << std::endl;

	std::vector<format::texture_subresource> irr_subres;
	std::vector<u8> irr_pixels_all;
	u32 irr_data_offset = 0;

	for(u32 layer = 0; layer < 6; layer++)
	{
		std::vector<u16> face_floats(irr_res * irr_res * 4);
		for(u32 y = 0; y < irr_res; y++)
		{
			float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(irr_res) * 2.0f - 1.0f;
			for(u32 x = 0; x < irr_res; x++)
			{
				float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(irr_res) * 2.0f - 1.0f;
				vec3 normal = cubemap_face_dir(layer, u, v);

				vec3 irradiance{0.0f, 0.0f, 0.0f};

				vec3 up = std::abs(normal.z) < 0.999f ? vec3{0.0f, 0.0f, 1.0f} : vec3{1.0f, 0.0f, 0.0f};
				vec3 right = vec3::normalize(vec3::cross(up, normal));
				up = vec3::cross(normal, right);

				float sample_delta = 0.05f;
				float nr_samples = 0.0f;

				for(float phi = 0.0f; phi < 2.0f * PI; phi += sample_delta)
				{
					for(float theta = 0.0f; theta < 0.5f * PI; theta += sample_delta)
					{
						vec3 tangent_sample = vec3{
							std::sin(theta) * std::cos(phi),
							std::sin(theta) * std::sin(phi),
							std::cos(theta)
						};
						vec3 sample_dir = right * tangent_sample.x + up * tangent_sample.y + normal * tangent_sample.z;

						vec3 sample_color = sample_equirectangular(hdr_data, width, height, vec3::normalize(sample_dir));
						irradiance = irradiance + sample_color * std::cos(theta) * std::sin(theta);
						nr_samples += 1.0f;
					}
				}
				irradiance = irradiance * (PI * 0.5f / nr_samples);

				int idx = (y * irr_res + x) * 4;
				face_floats[idx + 0] = float_to_half(irradiance.x);
				face_floats[idx + 1] = float_to_half(irradiance.y);
				face_floats[idx + 2] = float_to_half(irradiance.z);
				face_floats[idx + 3] = 0x3c00;
			}
		}

		rgba_surface surface{};
		surface.width = static_cast<int32_t>(irr_res);
		surface.height = static_cast<int32_t>(irr_res);
		surface.stride = surface.width * 8;
		surface.ptr = reinterpret_cast<u8*>(face_floats.data());

		u32 size_bytes = gpu_format_size(dst_fmt, irr_res, irr_res, 1u);
		irr_subres.push_back(format::texture_subresource{
			.mip = 0u,
			.layer = layer,
			.width = irr_res,
			.height = irr_res,
			.depth = 1u,
			.reserved = 0u,
			.offset = irr_data_offset,
			.size = size_bytes
		});

		size_t old_size = irr_pixels_all.size();
		irr_pixels_all.resize(old_size + size_bytes);
		CompressBlocksBC6H(&surface, irr_pixels_all.data() + irr_data_offset, &bc6h);
		irr_data_offset += size_bytes;
	}

	std::string irr_out = prefix + "_irr";
	write_texture_asset(irr_out, dst_fmt, format::texture_dimension::cube, irr_res, irr_res, 1u, 1u, 6u, irr_pixels_all, irr_subres);
	std::cout << "Wrote " << irr_out << std::endl;

	// ==========================================
	// 3. Specular Prefiltered Cubemap - hdriname_spec
	// ==========================================
	u32 spec_res = 128;
	u32 spec_mips = get_mip_levels(spec_res, spec_res);
	std::cout << "Generating Specular Prefiltered Map (" << spec_res << "x" << spec_res << ", mips=" << spec_mips << ")..." << std::endl;

	std::vector<format::texture_subresource> spec_subres;
	std::vector<u8> spec_pixels_all;
	u32 spec_data_offset = 0;

	for(u32 level = 0; level < spec_mips; level++)
	{
		u32 cur_res = std::max(4u, spec_res >> level);
		float roughness = static_cast<float>(level) / static_cast<float>(spec_mips - 1);

		for(u32 layer = 0; layer < 6; layer++)
		{
			std::vector<u16> face_floats(cur_res * cur_res * 4);
			const uint32_t SAMPLE_COUNT = 256;

			for(u32 y = 0; y < cur_res; y++)
			{
				float v = (static_cast<float>(y) + 0.5f) / static_cast<float>(cur_res) * 2.0f - 1.0f;
				for(u32 x = 0; x < cur_res; x++)
				{
					float u = (static_cast<float>(x) + 0.5f) / static_cast<float>(cur_res) * 2.0f - 1.0f;
					vec3 N = cubemap_face_dir(layer, u, v);
					vec3 R = N;
					vec3 V = R;

					vec3 prefiltered_color{0.0f, 0.0f, 0.0f};
					float total_weight = 0.0f;

					for(uint32_t i = 0; i < SAMPLE_COUNT; i++)
					{
						vec2 Xi = hammersley(i, SAMPLE_COUNT);
						vec3 H = importance_sample_ggx(Xi, roughness, N);
						vec3 L = vec3::normalize(H * (2.0f * vec3::dot(V, H)) - V);

						float dotNL = std::max(vec3::dot(N, L), 0.0f);
						if(dotNL > 0.0f)
						{
							vec3 sample_color = sample_equirectangular(hdr_data, width, height, L);
							prefiltered_color = prefiltered_color + sample_color * dotNL;
							total_weight += dotNL;
						}
					}

					if(total_weight > 0.0f)
					{
						prefiltered_color = prefiltered_color / total_weight;
					}

					int idx = (y * cur_res + x) * 4;
					face_floats[idx + 0] = float_to_half(prefiltered_color.x);
					face_floats[idx + 1] = float_to_half(prefiltered_color.y);
					face_floats[idx + 2] = float_to_half(prefiltered_color.z);
					face_floats[idx + 3] = 0x3c00;
				}
			}

			rgba_surface surface{};
			surface.width = static_cast<int32_t>(cur_res);
			surface.height = static_cast<int32_t>(cur_res);
			surface.stride = surface.width * 8;
			surface.ptr = reinterpret_cast<u8*>(face_floats.data());

			u32 size_bytes = gpu_format_size(dst_fmt, cur_res, cur_res, 1u);
			spec_subres.push_back(format::texture_subresource{
				.mip = level,
				.layer = static_cast<u32>(layer),
				.width = cur_res,
				.height = cur_res,
				.depth = 1u,
				.reserved = 0u,
				.offset = spec_data_offset,
				.size = size_bytes
			});

			size_t old_size = spec_pixels_all.size();
			spec_pixels_all.resize(old_size + size_bytes);
			CompressBlocksBC6H(&surface, spec_pixels_all.data() + spec_data_offset, &bc6h);
			spec_data_offset += size_bytes;
		}
	}

	std::string spec_out = prefix + "_spec";
	write_texture_asset(spec_out, dst_fmt, format::texture_dimension::cube, spec_res, spec_res, 1u, spec_mips, 6u, spec_pixels_all, spec_subres);
	std::cout << "Wrote " << spec_out << std::endl;

	stbi_image_free(hdr_data);
	std::cout << "All IBL cubemaps successfully generated and exported!" << std::endl;
	return 0;
}
