#pragma once

#include <penumbra/resource_format.hpp>

namespace penumbra::format
{

constexpr u16 material_schema_version = 1;

struct material_meta
{
	float albedo[4];
	float roughness;
	float metallic;
	float normal;
	float reflectivity;
	float alpha_cf;
	float emissive[3];
	float clearcoat_factor;
	float clearcoat_roughness_factor;
	u32 flags;
	u32 albedo_dep;
	u32 mro_dep;
	u32 normalmap_dep;
	u32 emissive_dep;
};

static_assert(sizeof(material_meta) == 76, "material_meta layout changed");

}
