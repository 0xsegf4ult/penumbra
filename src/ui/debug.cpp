#include <penumbra/ui.h>
#include <penumbra/base.h>
#include <penumbra/cvar.h>
#include <penumbra/fmt.h>

namespace penumbra::ui
{

static cvar_t memdbg
{
	.name = "dbg_memory",
	.type = CVAR_TYPE_INT,
	.int_defv = 0
};

void debug_init()
{
	cvar_register(&memdbg);
}

static void format_bytes(char* buf, usize buf_size, usize bytes) 
{
	if(bytes >= 1024 * 1024)
		stbsp_snprintf(buf, (int)buf_size, "%.2f MB", bytes / (1024.0 * 1024.0));
	else if(bytes >= 1024)
		stbsp_snprintf(buf, (int)buf_size, "%.1f KB", bytes / 1024.0);
	else
		stbsp_snprintf(buf, (int)buf_size, "%llu B", (unsigned long long)bytes);
}

static void memdbg_draw()
{
	if(!ImGui::Begin("Memory")) { ImGui::End(); return; }

	auto heap_stats = heap_stats_get();

	{
	char total_str[32];
	format_bytes(total_str, sizeof(total_str), heap_stats.live_bytes);
	ImGui::Text("Total: %s (%zu live allocs %zu frame)", total_str, heap_stats.live_allocs, heap_stats.frame_allocs);
	char peak_str[32];
	format_bytes(peak_str, sizeof(peak_str), heap_stats.peak_bytes);
	ImGui::Text("Peak: %s (%zu allocations)", peak_str, heap_stats.total_allocs);
	ImGui::Separator();
	}

	if(ImGui::BeginTable("Heap", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
		ImGui::TableSetupColumn("Tag",         ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Live",        ImGuiTableColumnFlags_WidthFixed, 95.0f);
                ImGui::TableSetupColumn("Peak",        ImGuiTableColumnFlags_WidthFixed, 95.0f);
                ImGui::TableSetupColumn("Live Allocs", ImGuiTableColumnFlags_WidthFixed, 85.0f);
                ImGui::TableHeadersRow();

		auto tags = heap_tags_get();
		for(usize i = 0; i < tags.len; i++) {
			const HeapTagRecord& t = tags[i];
			char live_str[32];
			char peak_str[32];
			format_bytes(live_str, sizeof(live_str), t.live_bytes);
			format_bytes(peak_str, sizeof(peak_str), t.peak_bytes);

			ImGui::TableNextRow();
			ImGui::TableNextColumn();

			ImGui::Text(STR_PRI, STR_FMT(t.name));

			ImGui::TableNextColumn();
			ImGui::TextUnformatted(live_str);
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(peak_str);

			ImGui::TableNextColumn();
			ImGui::Text("%zu", t.live_allocs);
		}

		ImGui::EndTable();
	}

	ImGui::Separator();

	if(ImGui::BeginTable("Arenas", 4, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
		ImGui::TableSetupColumn("Arena", ImGuiTableColumnFlags_WidthFixed, 130.0f);
		ImGui::TableSetupColumn("Parent", ImGuiTableColumnFlags_WidthFixed, 100.0f);
		ImGui::TableSetupColumn("Usage", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Peak", ImGuiTableColumnFlags_WidthFixed, 90.0f);
		ImGui::TableHeadersRow();

		for(Arena* a = debug_arena_list(); a != nullptr; a = a->next) {
			ImGui::TableNextRow();
			ImGui::TableNextColumn();

			ImGui::Text(STR_PRI, STR_FMT(a->name));
			ImGui::TableNextColumn();
			if(a->parent)
				ImGui::Text(STR_PRI, STR_FMT(a->parent->name));
			else
				ImGui::TextDisabled("-");

			ImGui::TableNextColumn();

			char used_str[32];
			char cap_str[32];
			char peak_str[32];
			char free_str[32];
			char overlay[72];
			format_bytes(used_str, sizeof(used_str), a->pos);
			format_bytes(cap_str, sizeof(cap_str), a->size);
			format_bytes(peak_str, sizeof(peak_str), a->high_water);
			format_bytes(free_str, sizeof(free_str), a->size - a->pos);
			stbsp_snprintf(overlay, sizeof(overlay), "%s / %s", used_str, cap_str);

			f32 pct = a->size > 0 ? (f32)a->pos / (f32)a->size : 0.0f;
			ImGui::ProgressBar(pct, ImVec2(-1.0f, 0.0f), overlay);
			if(ImGui::IsItemHovered()) {
				ImGui::SetTooltip("Used: %s\nPeak: %s\nCapacity: %s\nFree: %s",
					used_str, cap_str, peak_str, free_str
				);
			}

			ImGui::TableNextColumn();
			ImGui::TextUnformatted(peak_str);
		}
		ImGui::EndTable();
	}

	ImGui::End();
}

void draw_debug_tools()
{
	if(memdbg.int_v)
		memdbg_draw();
}

}
