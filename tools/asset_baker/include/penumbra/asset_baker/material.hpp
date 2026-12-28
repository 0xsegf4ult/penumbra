#pragma once

#include <penumbra/base.h>
#include <penumbra/math.h>

#include <string>
#include <string_view>
#include <vector>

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
	std::string_view albedo_path{};
	std::string_view mro_path{};
	std::string_view normalmap_path{};
	std::string_view emissive_path{};
};

bool build_material_resource(
	const material_desc& desc,
	std::vector<u8>& out,
	std::string& error);

}
