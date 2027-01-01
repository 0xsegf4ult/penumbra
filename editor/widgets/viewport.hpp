#pragma once

#include <widgets/widget.hpp>
#include <penumbra/gpu.h>
#include <penumbra/renderer.h>
#include <penumbra/base.h>
#include <penumbra/transform.h>

namespace penumbra
{

struct WorldState;

enum class ViewportTool
{
	Translate,
	Rotate,
	Scale,
	Fly
};

struct Viewport
{
	Widget widget;
	GPUTextureDescriptor* render_target{nullptr};
	WorldState* world{nullptr};

	Mat4f view;
	Mat4f proj;

	GPUPipeline vb_picking_cs;
	GPUPointer picking_buffer;
	Vec2u picking_pos{0u, 0u};

	ViewportTool tool{ViewportTool::Translate};

	Viewport(GPUTextureDescriptor* rt, WorldState* ws);
	~Viewport();

	void update_render_target(GPUTextureDescriptor* rt);
	void update_camera(const Mat4f& v, const Mat4f& p);
	void configure();

	void set_tool(ViewportTool tool);
	ViewportTool get_tool() const
	{
		return tool;
	}

	void on_draw();
private:
	void transform_gizmo(f32 root_x, f32 root_y);
	void object_picking(GPUCommandBuffer cmd, visbuffer_data vb_data, u32 frame_index);
};

}
