#pragma once

#include <penumbra/math/transform.hpp>
#include <penumbra/types.hpp>
#include <string>
#include <vector>

namespace penumbra
{

struct animation_resource_header
{
	u32 channel_count;
	u32 ref_skeleton_offset;
	u32 channel_table_offset;
	u32 padding;
};

struct animation_resource_channel
{
	u32 keyframe_count;
	u32 timestamp_offset;
	u32 value_offset;
	u32 bone;
	u32 path;
	u32 interp;
};

struct skeleton_resource_header
{
	u32 bone_count;
	u32 name_table_offset;
	u32 transform_table_offset;
	u32 parent_table_offset;
	u32 matrix_table_offset;
};

enum animation_path_t
{
	ANIM_PATH_TRANSLATION,
	ANIM_PATH_ROTATION,
	ANIM_PATH_SCALE
};

enum animation_interp_t
{
	ANIM_INTERP_CONSTANT,
	ANIM_INTERP_LINEAR,
	ANIM_INTERP_CUBICSPLINE
};

struct anim_channel
{
	u32 bone;
	animation_path_t path;
	animation_interp_t interp;

	std::vector<float> timestamps;
	std::vector<float> values;
};

struct animation_resource
{
	std::string name;
	std::vector<anim_channel> channels;

	float start_time;
	float end_time;
};

struct skeleton_resource
{
	std::string name;

	std::vector<std::string> bone_names;
	std::vector<Transform> bone_transforms;
	std::vector<u16> bone_parents;
	std::vector<mat4> bone_inv_bind_matrices;

	u16 bone_count;
};

}
