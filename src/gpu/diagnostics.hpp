#pragma once

#include <penumbra/gpu.hpp>

#include <string>
#include <string_view>

namespace penumbra
{

const char* gpu_diag_queue_name(GPUQueue queue);

bool gpu_diag_queue_watermark(GPUQueue queue, u64& out);
void gpu_diag_record_submit(GPUQueue queue, u64 timeline, std::string_view label);
void gpu_diag_check_stalls();

[[noreturn]] void gpu_diag_report(std::string reason);

void gpu_diagnostics_init();
void gpu_diagnostics_shutdown();

}
