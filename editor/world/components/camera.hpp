#pragma once

#include <penumbra/base.h>
#include <math.h>

namespace penumbra
{

enum CameraProjection : s32
{
	CAMERA_PROJECTION_PERSPECTIVE,
	CAMERA_PROJECTION_ORTHOGRAPHIC
};

struct camera_component
{
	f32 vertical_fov{70.0f};
	f32 near_plane{0.1f};
	f32 far_plane{100.0f};
	CameraProjection projection{CAMERA_PROJECTION_PERSPECTIVE};

	f32 aperture{8.0f};
	f32 shutter_speed{60.0f};
	f32 iso{100.0f};
	f32 exposure_compensation{0.0f};

	f32 get_exposure() const
	{
		f32 ev100 = log2f(((aperture * aperture) / (1.0f / shutter_speed)) * (100 / iso)) - exposure_compensation;
		return 1.0f / (1.2f * powf(2.0f, ev100));
	}
};

}
