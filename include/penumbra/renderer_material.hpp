#pragma once

#include <penumbra/base.h>
#include <penumbra/gpu.hpp>
#include <penumbra/resource_id.hpp>
#include <penumbra/format/texture.hpp>
#include <span>

namespace penumbra
{

format::texture_format texture_format_from_gpu(GPUFormat format);
GPUFormat gpu_format_from_texture_format(format::texture_format format);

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
        Vec4f albedo{1.0f, 1.0f, 1.0f, 1.0f};
        f32 roughness{1.0f};
        f32 metallic{1.0f};
        f32 normal{1.0f};
        f32 reflectivity{0.5f};
        f32 alpha_cf{0.5f};
        Vec3f emissive{0.0f, 0.0f, 0.0f};
};

struct clearcoat_info
{
        f32 factor{1.0f};
        f32 roughness_factor{1.0f};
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
