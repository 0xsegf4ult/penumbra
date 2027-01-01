#pragma once

#include <widgets/widget.hpp>
#include <world/state.hpp>

namespace penumbra
{

struct Inspector
{
	Widget widget;
	WorldState* world{nullptr};

	explicit Inspector(WorldState* ws);

	void on_draw();
};

}
