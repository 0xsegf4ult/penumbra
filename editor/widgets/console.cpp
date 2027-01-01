#include <widgets/console.hpp>
#include <widgets/widget.hpp>

#include <penumbra/base.h>
#include <penumbra/cmd.h>
#include <penumbra/ui.h>

namespace penumbra
{

static void console_on_draw(Widget* widget, void* userdata)
{
	(void)widget;
	static_cast<ConsoleWidget*>(userdata)->on_draw();
}

ConsoleWidget::ConsoleWidget(Arena* arena) : arena{arena}
{
	widget_init(widget, "Console", 0, nullptr, console_on_draw, this);
	widget.open = false;
	items = array_init<String>(arena, 32);
	history = array_init<String>(arena, 32);
	input_buffer[0] = '\0';
}

void ConsoleWidget::on_draw()
{
	const f32 footer_reserve = ImGui::GetStyle().ItemSpacing.y + ImGui::GetFrameHeightWithSpacing();

	if(ImGui::BeginChild("ScrollingRegion", ImVec2(0, -footer_reserve), ImGuiChildFlags_NavFlattened, ImGuiWindowFlags_HorizontalScrollbar))
	{
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4, 1));

		for(usize i = 0; i < items.len; i++)
			ImGui::TextUnformatted(items.data[i].data);

		ImGui::PopStyleVar();
	}
	ImGui::EndChild();
	ImGui::Separator();

	bool reclaim_focus = false;
	ImGuiInputTextFlags input_text_flags = ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_EscapeClearsAll | ImGuiInputTextFlags_CallbackCompletion | ImGuiInputTextFlags_CallbackHistory;

	if(ImGui::InputText("Input", input_buffer, sizeof(input_buffer), input_text_flags, [](ImGuiInputTextCallbackData* data)
	{
		switch(data->EventFlag)
		{
		case ImGuiInputTextFlags_CallbackCompletion:
			break;
		case ImGuiInputTextFlags_CallbackHistory:
			break;
		}

		return 0;
	}))
	{
		const String cmd = str_from_cstr(input_buffer);
		cmd_executestring(cmd);

		array_push(&items, str_pushf(arena, "# " STR_PRI, STR_FMT(cmd)));
		array_push(&history, str_push_copy(arena, cmd));
		input_buffer[0] = '\0';
		reclaim_focus = true;
	}

	ImGui::SetItemDefaultFocus();
	if(reclaim_focus)
		ImGui::SetKeyboardFocusHere(-1);
}

}
