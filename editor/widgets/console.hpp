#pragma once

#include <widgets/widget.hpp>
#include <penumbra/base.h>

namespace penumbra
{

struct ConsoleWidget
{
	Widget widget;
	Arena* arena{nullptr};
	Array<String> items;
	Array<String> history;
	char input_buffer[256];

	explicit ConsoleWidget(Arena* arena);

	void on_draw();
	bool is_open() const { return widget.open; }
	void set_open(bool state) { widget.open = state; }
};

}
