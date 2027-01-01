#pragma once

#include <penumbra/resource.h>

namespace penumbra
{

struct EnvironmentMap
{
	ResourceID sky;
	ResourceID irradiance;
	ResourceID prefiltered;
};

inline EnvironmentMap load_envmap(Arena* arena, String path)
{
	EnvironmentMap res{};

	res.sky = resource_manager_load(str_pushf(arena, STR_PRI "_env", STR_FMT(path)));
	res.irradiance = resource_manager_load(str_pushf(arena, STR_PRI "_irr", STR_FMT(path)));
	res.prefiltered = resource_manager_load(str_pushf(arena, STR_PRI "_spec", STR_FMT(path)));

	return res;
}

}
