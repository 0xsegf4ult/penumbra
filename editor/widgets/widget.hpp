#pragma once
#include <penumbra/math.h>
#include <penumbra/ui.hpp>
#include <string>

namespace penumbra
{

class Widget
{
public:
	Widget(std::string_view title, ImGuiWindowFlags flags = 0) : title{title}, wflags{flags} {}
	virtual ~Widget() = default;

	virtual void configure() {}
	virtual void on_draw() {}
	
	Vec2u get_size() const
	{
		return size;
	}

	void draw()
	{
		if(!open)
			return;

		configure();
		
		if(ImGui::Begin(title.data(), &open, wflags))
		{	
			on_draw();

			size.x = ImGui::GetWindowWidth();
			size.y = ImGui::GetWindowHeight();
		}
		
		ImGui::End();
	}

	bool is_open() const
	{
		return open;
	}

	void set_open(bool state)
	{
		open = state;
	}
protected:
	std::string_view title;
	ImGuiWindowFlags wflags;
	Vec2u size{0u, 0u};
	bool open{true};
};

}
