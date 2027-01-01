#pragma once

#include <penumbra/base.h>
#include <penumbra/transform.h>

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

	Array<f32> timestamps;
	Array<f32> values;
};

struct animation_resource
{
	String name;
	Array<anim_channel> channels;

	f32 start_time;
	f32 end_time;
};

struct skeleton_resource
{
	String name;

	Array<String> bone_names;
	Array<Transform> bone_transforms;
	Array<u16> bone_parents;
	Array<Mat4f> bone_inv_bind_matrices;

	u16 bone_count;
};

}
