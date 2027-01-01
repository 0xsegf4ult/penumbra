#pragma once

#include <penumbra/base.h>
#include <penumbra/math.h>

namespace penumbra::asset_baker
{

struct material_desc
{
	Vec4f albedo{1.0f, 1.0f, 1.0f, 1.0f};
	f32 roughness{1.0f};
	f32 metallic{1.0f};
	f32 normal{1.0f};
	f32 reflectivity{0.5f};
	f32 alpha_cutoff{0.5f};
	Vec3f emissive{0.0f, 0.0f, 0.0f};
	f32 clearcoat_factor{1.0f};
	f32 clearcoat_roughness_factor{1.0f};
	u32 flags{0u};

	// Texture paths are relative to the material resource file. Empty means no dependency.
	String albedo_path{};
	String mro_path{};
	String normalmap_path{};
	String emissive_path{};
};

bool build_material_resource(
	Arena* arena,
	const material_desc& desc,
	Slice<u8>* out,
	String* error = nullptr);

}
