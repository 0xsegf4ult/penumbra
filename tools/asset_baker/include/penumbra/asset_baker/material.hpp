#pragma once

#include <penumbra/math/vector.hpp>
#include <penumbra/types.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace penumbra::asset_baker
{

struct material_desc
{
	vec4 albedo{1.0f};
	float roughness{1.0f};
	float metallic{1.0f};
	float normal{1.0f};
	float reflectivity{0.5f};
	float alpha_cutoff{0.5f};
	vec3 emissive{0.0f};
	float clearcoat_factor{1.0f};
	float clearcoat_roughness_factor{1.0f};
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
