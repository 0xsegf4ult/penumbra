#pragma once

#include <penumbra/gpu.hpp>

namespace penumbra
{

struct visibility_buffer;

void renderer_transparent_init();
void renderer_transparent_cleanup();
void renderer_transparent_draw(visibility_buffer& visbuffer, GPUCommandBuffer cmd);

}
