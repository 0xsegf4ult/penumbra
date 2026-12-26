#pragma once

#include <penumbra/resource.hpp>
#include <penumbra/vfs.hpp>

namespace penumbra
{

struct EnvironmentMap
{
	ResourceID sky;
	ResourceID irradiance;
	ResourceID prefiltered;
};

inline EnvironmentMap load_envmap(vfs_path path)
{
	EnvironmentMap res{};

	auto sky_path = vfs_path(path) += "_env";
	res.sky = resource_manager_load(sky_path);

	auto irr_path = vfs_path(path) += "_irr";
	res.irradiance = resource_manager_load(irr_path);

	auto spec_path = vfs_path(path) += "_spec";
	res.prefiltered = resource_manager_load(spec_path);

	return res;
}

}
