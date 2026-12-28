#pragma once

#include <penumbra/base.h>
#include <penumbra/math.h>

namespace penumbra
{

struct Transform
{
	Vec3f pos 	= {0.0f, 0.0f, 0.0f};
	Quatf rot 	= {0.0f, 0.0f, 0.0f, 1.0f};
	Vec3f scale 	= {1.0f, 1.0f, 1.0f};
};

assert_size(Transform, 40);

inline constexpr Transform transform_compose(Vec3f pos, Quatf rot, Vec3f scale)
{
	return {pos, rot, scale};
};

inline constexpr Transform transform_identity()
{
	return {
		{0.0f, 0.0f, 0.0f},
		{0.0f, 0.0f, 0.0f, 1.0f},
		{1.0f, 1.0f, 1.0f}
	};
}

inline Transform transform_mul(Transform parent, Transform child)
{
	Transform out;

	out.pos = parent.pos + quatf_rotate_vec3f(parent.rot, vec3f_smul(parent.scale, child.pos));
	out.rot = quatf_normalize(quatf_mul(parent.rot, child.rot));
	out.scale = vec3f_smul(parent.scale, child.scale);
	return out;
}

inline Mat4f transform_to_mat4f(Transform t)
{
	Quatf q = t.rot;
	f32 xx = q.x * q.x; 
        f32 yy = q.y * q.y; 
	f32 zz = q.z * q.z;
	f32 xy = q.x * q.y; 
	f32 xz = q.x * q.z; 
	f32 yz = q.y * q.z;
	f32 wx = q.w * q.x; 
	f32 wy = q.w * q.y;
        f32 wz = q.w * q.z;

	Mat4f r{};
	r.cols[0] = {
		(1.0f - 2.0f * (yy + zz)) * t.scale.x,
		(2.0f * (xy + wz))        * t.scale.x,
		(2.0f * (xz - wy))        * t.scale.x,
		0.0f
	};
	r.cols[1] = {
		(2.0f * (xy - wz))        * t.scale.y,
		(1.0f - 2.0f * (xx + zz)) * t.scale.y,
		(2.0f * (yz + wx))        * t.scale.y,
		0.0f
	};
	r.cols[2] = {
		(2.0f * (xz + wy))        * t.scale.z,
		(2.0f * (yz - wx))        * t.scale.z,
		(1.0f - 2.0f * (xx + yy)) * t.scale.z,
		0.0f
	};
	r.cols[3] = { t.pos.x, t.pos.y, t.pos.z, 1.0f };
	return r;
}

inline Mat4f transform_to_mat4f_unscaled(Transform t)
{
	Mat4f rotm = mat4f_from_quatf(t.rot);
	rotm.cols[3] = {t.pos, 1.0f};
	return rotm;
}

inline Mat4f transform_to_view_mat4f_unscaled(Transform t)
{
	Mat4f view = mat4f_from_quatf(quatf_conjugate(t.rot));
	Vec3f inv_pos = -mat4f_muld(view, t.pos);
	view.cols[3] = {inv_pos, 1.0f};
	return view;
}

}
