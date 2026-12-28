#pragma once

#include <penumbra/base.h>
#include <penumbra/math.h>

namespace penumbra
{

struct directional_light_component
{
	Vec3f direction;
	Vec3f color;
	f32 intensity;
};

struct point_light_component
{
	Vec3f color{1.0f, 1.0f, 1.0f};
	f32 intensity{1500.0f};
	f32 radius{5.0f};
	u32 offset{0u};
	bool shadowcast{true};
};

struct spotlight_component
{
	Vec3f direction{0.0f, 0.0f, -1.0f};
	Vec3f color{1.0f, 1.0f, 1.0f};
	f32 intensity{1500.0f};
	f32 range{16.0f};
	f32 inner_cone{42.5f};
	f32 outer_cone{45.0f};
	u32 offset{0u};
	bool shadowcast{true};
};

}
