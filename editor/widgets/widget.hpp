#pragma once

#include <penumbra/base.h>
#include <penumbra/math.h>
#include <penumbra/ui.h>

namespace penumbra
{

struct Widget;
using widget_callback = void (*)(Widget*, void*);

struct Widget
{
	String title;
	ImGuiWindowFlags wflags{0};
	Vec2u size{0u, 0u};
	bool open{true};
	widget_callback configure{nullptr};
	widget_callback on_draw{nullptr};
	void* userdata{nullptr};

	Vec2u get_size() const
	{
		return size;
	}

	bool is_open() const
	{
		return open;
	}

	void set_open(bool state)
	{
		open = state;
	}
};

inline void widget_init(
	Widget& widget,
	String title,
	ImGuiWindowFlags flags = 0,
	widget_callback configure = nullptr,
	widget_callback on_draw = nullptr,
	void* userdata = nullptr)
{
	widget = {};
	widget.title = title;
	widget.wflags = flags;
	widget.configure = configure;
	widget.on_draw = on_draw;
	widget.userdata = userdata;
	widget.open = true;
}

inline void widget_draw(Widget& widget)
{
	if(!widget.open)
		return;

	if(widget.configure)
		widget.configure(&widget, widget.userdata);

	if(ImGui::Begin(widget.title.data, &widget.open, widget.wflags))
	{
		if(widget.on_draw)
			widget.on_draw(&widget, widget.userdata);

		widget.size.x = static_cast<u32>(ImGui::GetWindowWidth());
		widget.size.y = static_cast<u32>(ImGui::GetWindowHeight());
	}

	ImGui::End();
}

}
