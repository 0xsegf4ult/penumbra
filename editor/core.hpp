#pragma once

#include <penumbra/base.h>
#include <penumbra/gpu.h>
#include <penumbra/ui.h>
#include <penumbra/window.h>
#include <widgets/widget.hpp>
#include <widgets/viewport.hpp>
#include <widgets/scenegraph.hpp>
#include <widgets/inspector.hpp>
#include <widgets/console.hpp>

namespace penumbra
{

struct WorldState;

class Editor
{
public:
	Editor(window_t wnd, WorldState* ws, Arena* arena, int argc, const char** argv);
	~Editor();

	void fixed_update(double dt);
	void variable_update(double dt);
	void draw_ui();
private:
	void create_rendertarget();
	void update_main_camera();
	void update_env();
	void menubar_draw();

	void try_patch_prefab(String name);

	window_t window;
	WorldState* world;
	Arena* arena;
	Vec2u last_vp_size{800u, 600u};
	GPUTexture framebuffer_tex;
	GPUTextureDescriptor framebuffer;

	Viewport widget_viewport;
	ScenegraphView widget_scenegraph;
	Inspector widget_inspector;
	ConsoleWidget widget_console;
};

}
