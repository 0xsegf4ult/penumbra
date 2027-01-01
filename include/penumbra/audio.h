#pragma once

#include <penumbra/base.h>

namespace penumbra {

void audio_init();
void audio_shutdown();
void audio_play(Slice<u8> data, Slice<u8> spec);

}
