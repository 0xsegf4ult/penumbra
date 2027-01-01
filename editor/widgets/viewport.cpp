#include <widgets/viewport.hpp>
#include <widgets/widget.hpp>
#include <world/state.hpp>
#include <world/components/render.hpp>

#include <penumbra/input.h>
#include <penumbra/ecs.hpp>
#include <penumbra/gpu.h>
#include <penumbra/renderer.h>
#include <penumbra/transform.h>
#include <penumbra/ui.h>
#include <penumbra/base.h>

namespace penumbra
{

static void viewport_configure(Widget* widget, void* userdata)
{
	(void)widget;
	static_cast<Viewport*>(userdata)->configure();
}

static void viewport_on_draw(Widget* widget, void* userdata)
{
	(void)widget;
	static_cast<Viewport*>(userdata)->on_draw();
}

Viewport::Viewport(GPUTextureDescriptor* rt, WorldState* ws) : render_target{rt}, world{ws}
{
	widget_init(
		widget,
		"Viewport",
		ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse,
		viewport_configure,
		viewport_on_draw,
		this);

	auto scratch = scratch_get();

	vb_picking_cs = gpu_create_compute_pipeline(gpu_load_shader(scratch.arena, "engine://shaders/visbuffer_picking"));
	gpu_set_pipeline_debug_name(vb_picking_cs, "visbuffer_picking");
	scratch_end(scratch);

	picking_buffer = gpu_allocate_memory(sizeof(uint32_t), GPU_MEMORY_READBACK, GPU_BUFFER_STORAGE);
	//renderer_hook_visbuffer([this](GPUCommandBuffer cmd, visbuffer_data vb_data, u32 frame_index){object_picking(cmd, vb_data, frame_index);});
}

Viewport::~Viewport()
{
	gpu_free_memory(picking_buffer);
	gpu_destroy_pipeline(vb_picking_cs);
}

void Viewport::update_render_target(GPUTextureDescriptor* rt)
{
	render_target = rt;
}

void Viewport::update_camera(const Mat4f& v, const Mat4f& p)
{
	view = v;
	proj = p;
}

void Viewport::configure() 
{
	ImGui::SetNextWindowSize(ImVec2(800, 600), ImGuiCond_FirstUseEver);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
}

void Viewport::set_tool(ViewportTool tool)
{
	auto last_tool = this->tool;
	this->tool = tool;

	if(tool == ViewportTool::Fly)
	{
		input_set_mouse_capture(true);
	} 
	else if(last_tool == ViewportTool::Fly)
	{
		input_set_mouse_capture(false);
	}
}

void Viewport::on_draw() 
{
	auto g_root_x = ImGui::GetWindowPos().x + ImGui::GetCursorPosX();
	auto g_root_y = ImGui::GetWindowPos().y + ImGui::GetCursorPosY();
	ImGui::Image(ImTextureID(intptr_t(render_target)), ImVec2(widget.size.x, widget.size.y), ImVec2(0, 0), ImVec2(1, 1));
	
	auto& camera_transform = world->entities.get<Transform>(world->main_camera);
	if(tool != ViewportTool::Fly && ImGui::IsItemHovered() && ImGui::IsMouseDown(ImGuiMouseButton_Middle))
	{
		auto delta = input_get_mouse_delta();
		auto rot = camera_transform.rot;

		if(ImGui::IsKeyDown(ImGuiKey_LeftShift))
		{
			Vec3f front = mat4f_muld(mat4f_from_quatf(rot), vec3f_world_forward());
			Vec3f right = vec3f_normalize(vec3f_cross(front, vec3f_world_up())); 
			
			Vec3f target_dir{0.0f, 0.0f, 0.0f};
			if(delta.x < 0.0)
				target_dir += right;
			else if(delta.x > 0.0)
				target_dir -= right;

			if(delta.y < 0.0)
				target_dir -= front;
			else if(delta.y > 0.0)
				target_dir += front;

			camera_transform.pos += (target_dir * 3.0f * ImGui::GetIO().DeltaTime);
		}
		else
		{
			Quatf yaw = quatf_from_axis_angle(vec3f_world_up(), -delta.x * DEG2RAD * 0.2f);
			Quatf pitch = quatf_from_axis_angle(vec3f_world_right(), -delta.y * DEG2RAD * 0.2f);
			camera_transform.rot = quatf_normalize(quatf_mul(quatf_mul(yaw, rot), pitch)); 
		}
	}
	else if(tool == ViewportTool::Fly)
	{
		auto rot = camera_transform.rot;
		auto delta = input_get_mouse_delta();

		Quatf yaw = quatf_from_axis_angle(vec3f_world_up(), -delta.x * DEG2RAD * 0.2f);
		Quatf pitch = quatf_from_axis_angle(vec3f_world_right(), -delta.y * DEG2RAD * 0.2f);
		camera_transform.rot = quatf_normalize(quatf_mul(quatf_mul(yaw, rot), pitch));;

		Vec3f target_dir {0.0f, 0.0f, 0.0f};
		Vec3f front = mat4f_muld(mat4f_from_quatf(camera_transform.rot), vec3f_world_forward());
		Vec3f right = vec3f_normalize(vec3f_cross(front, vec3f_world_up()));
		if(ImGui::IsKeyDown(ImGuiKey_W))
			target_dir += front;
		if(ImGui::IsKeyDown(ImGuiKey_S))
			target_dir -= front;
		if(ImGui::IsKeyDown(ImGuiKey_A))
			target_dir -= right;
		if(ImGui::IsKeyDown(ImGuiKey_D))
			target_dir += right;

		if(ImGui::IsKeyDown(ImGuiKey_Escape))
			set_tool(ViewportTool::Translate);

		camera_transform.pos += (target_dir * 3.0f * ImGui::GetIO().DeltaTime);
	}

	transform_gizmo(g_root_x, g_root_y);

	picking_pos.x = u32_min(u32(ImGui::GetIO().MousePos.x - g_root_x), widget.size.x);
	picking_pos.y = u32_min(u32(ImGui::GetIO().MousePos.y - g_root_y), widget.size.y);
	u32 object_id = *reinterpret_cast<u32*>(gpu_map_memory(picking_buffer));

	if(ImGui::IsItemHovered() && ImGui::IsMouseDown(ImGuiMouseButton_Left) && !ImGuizmo::IsUsing())
	{
		if(object_id == 0)
		{
			world->selected_entity = world->env;
		}
		else
		{
			for(auto [entity, robj] : world->entities.view<render_object_component>().each())
			{
				if((robj.renderer_objectID & 0xFFFFFF) == object_id)
					world->selected_entity = entity;
			}
		}	
	}

	ui::draw_device_overlay({u32(g_root_x), u32(g_root_y)});
	ImGui::PopStyleVar(2);
}

void Viewport::transform_gizmo(f32 root_x, f32 root_y)
{
	if(world->selected_entity == ecs::null)
		return;

	auto& transform = world->entities.get<Transform>(world->selected_entity);
	Mat4f obj_mtx = get_entity_world_matrix(world->entities, world->selected_entity);

	ImGuizmo::SetOrthographic(false);
	ImGuizmo::SetDrawlist();
	ImGuizmo::SetRect(root_x, root_y, float(widget.size.x), float(widget.size.y));

	// ImGuizmo uses OpenGL NDC
	proj[1][1] *= -1.0f;

	int op;
	switch(tool)
	{
	case ViewportTool::Translate:
		op = ImGuizmo::OPERATION::TRANSLATE;
		break;
	case ViewportTool::Rotate:
		op = ImGuizmo::OPERATION::ROTATE;
		break;
	case ViewportTool::Scale:	
		op = ImGuizmo::OPERATION::SCALE;
		break;
	default:
		return;
	}

	bool snap = ImGui::IsKeyDown(ImGuiMod_Ctrl);
	f32 snapping = 0.5f;
	if(tool == ViewportTool::Rotate)
		snapping = 45.0f;

	Vec3f snap_values{snapping, snapping, snapping};

	Mat4f delta;
	ImGuizmo::Manipulate(&view[0][0], &proj[0][0], static_cast<ImGuizmo::OPERATION>(op), ImGuizmo::LOCAL, &obj_mtx[0][0], &delta[0][0], snap ? &snap_values.x : nullptr);
	if(ImGuizmo::IsUsing())
	{
		//FIXME: Mat4f decomposition
	/*	auto [nt, nr, ns] = decompose(delta);
		if(tool == ViewportTool::Translate)
			transform.translation += nt;
		else if(tool == ViewportTool::Rotate)
			transform.rotation = transform.rotation * nr;
		else if(tool == ViewportTool::Scale)
			transform.scale = ns;
*/
		world->entities.emplace_or_replace<transform_dirty_t>(world->selected_entity);
	}
}

void Viewport::object_picking(GPUCommandBuffer cmd, visbuffer_data vb_data, u32 frame_index)
{
	gpu_set_pipeline(cmd, vb_picking_cs);

	struct ShaderData
	{
		GPUDevicePointer instances;
		GPUDevicePointer output;
		Vec2u picking_pos;
		u32 visbuffer_tex;
	} shader_data;
	shader_data.instances = vb_data.instances;
	shader_data.output = gpu_host_to_device_pointer(picking_buffer);
	shader_data.picking_pos = picking_pos;
	shader_data.visbuffer_tex = vb_data.texture->handle;

	gpu_dispatch(cmd, &shader_data, {1u, 1u, 1u});
}

}
