#pragma once

#include <penumbra/resource_id.hpp>
#include <penumbra/gpu.hpp>
#include <penumbra/types.hpp>
#include <span>

namespace penumbra
{

struct texture_resource_header
{
        GPUFormat format;
        u32 num_subres;
        u32 subres_desc_offset;
        u32 padding;
};

struct texture_subresource
{
        u32 width;
        u32 height;
        u32 level;
        u32 layer;
        u32 data_offset;
        u32 data_size_bytes;
};

struct texture_resource
{
        GPUTexture texture;
        GPUTextureDescriptor descriptor;
        u64 syncval;
};

enum material_flags_t : u32
{
        MATERIAL_ALPHA_MASK     = 0x1,
        MATERIAL_ALPHA_BLEND    = 0x2,
        MATERIAL_DOUBLE_SIDED   = 0x4,
        MATERIAL_CLEARCOAT      = 0x8,
        MATERIAL_ANISOTROPIC    = 0x10
};

struct material_factors
{
        vec4 albedo{1.0f};
        float roughness{1.0f};
        float metallic{1.0f};
        float normal{1.0f};
        float reflectivity{0.5f};
        float alpha_cf{0.5f};
        vec3 emissive{0.0f};
};

struct clearcoat_info
{
        float factor{1.0f};
        float roughness_factor{1.0f};
};

struct material_file_format
{
	material_factors factors;
	u32 flags;

	u64 albedo;
	u64 mro;
	u64 normalmap;
	u64 emissive;

	clearcoat_info clearcoat;
};

struct material_resource
{
        material_factors factors;
        u32 flags;

        ResourceID albedo;
        ResourceID mro;
        ResourceID normalmap;
        ResourceID emissive;

        clearcoat_info clearcoat;
};

struct render_material_data
{
	material_factors factors{};
	u32 flags{0u};

	u32 albedo{0u};
	u32 mro{0u};
	u32 normalmap{0u};
	u32 emissive{0u};

	clearcoat_info clearcoat{};
};

void renderer_write_texture(GPUTexture texture, std::span<const u8> data, u32 num_mips, u32 num_layers);
void renderer_write_material(u32 offset, const render_material_data& data);

}
