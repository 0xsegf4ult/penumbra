#pragma once

#include <penumbra/base.h>

namespace penumbra
{

void* heap_allocate(usize size);
void heap_free(void* ptr);

}
