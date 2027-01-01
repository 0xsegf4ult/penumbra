#pragma once

#include <penumbra/base.h>
#include <penumbra/math.h>
#include <penumbra/gpu.h>
#include <penumbra/window.h>

#include <imgui_internal.h>
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>
#include <ImGuizmo.h>

namespace penumbra {

using imgui_hook_fn = void (*)(void*);
bool imgui_backend_init(window_t window, Arena* arena);
void imgui_backend_shutdown();
void imgui_backend_render(GPUCommandBuffer cmd, f64 dt);
void imgui_add_hook(imgui_hook_fn hook, void* userdata = nullptr);

namespace ui {

void debug_init();
void device_overlay_init();

void draw_debug_tools();
void draw_device_overlay(Vec2u root = {0u, 0u});

}

}
