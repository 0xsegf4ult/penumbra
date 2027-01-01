#pragma once

#include <widgets/widget.hpp>

#include <penumbra/ecs.hpp>
#include <penumbra/base.h>

namespace penumbra
{

struct WorldState;

struct ScenegraphView
{
	Widget widget;
	WorldState* world{nullptr};

	explicit ScenegraphView(WorldState* ws);

	void on_draw();
private:
	bool tree_draw(ecs::entity ent, u32& ctr);
};

}
