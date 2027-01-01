#pragma once

#include <penumbra/gpu.h>
#include <penumbra/base.h>

namespace penumbra
{

String gpu_diag_queue_name(GPUQueue queue);

bool gpu_diag_queue_watermark(GPUQueue queue, u64& out);
void gpu_diag_record_submit(GPUQueue queue, u64 timeline, String label);
void gpu_diag_check_stalls();

[[noreturn]] void gpu_diag_report(const char* fmt, ...);

void gpu_diagnostics_init();
void gpu_diagnostics_shutdown();

}
