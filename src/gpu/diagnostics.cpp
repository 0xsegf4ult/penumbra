#include "diagnostics.hpp"

#include <penumbra/cmd.hpp>
#include <penumbra/config.hpp>
#include <penumbra/log.hpp>
#include <penumbra/panic.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <ctime>
#include <format>
#include <fstream>
#include <string>
#include <vector>

namespace penumbra
{

using diag_clock = std::chrono::steady_clock;

constexpr u32 diag_ring_size = 64;
constexpr u32 diag_queue_count = 3;
constexpr auto diag_stall_timeout = std::chrono::milliseconds(2000);
constexpr auto diag_stall_check_interval = std::chrono::milliseconds(100);

struct submit_record
{
	u64 timeline{0};
	u64 seq{0};
	GPUQueue queue{GPU_QUEUE_INVALID};
	diag_clock::time_point submitted{};
	char label[64]{};
};

static std::array<std::array<submit_record, diag_ring_size>, diag_queue_count> diag_records;
static std::array<u32, diag_queue_count> diag_record_write;
static u64 diag_submit_seq = 0;

static gpu_report_hook diag_report_hook = nullptr;
static bool diag_in_report = false;
static diag_clock::time_point diag_last_stall_check{};

static constexpr u32 diag_queue_index(GPUQueue queue)
{
	return u32(queue) - 1u;
}

static void diag_build_report(std::string& out, std::string_view reason)
{
	out += std::format("penumbra gpu report: {}\n", reason);
	out += std::format("git: {}\n", config::git_hash);
	out += std::format("device: {}\n", gpu_get_properties().device_name);

	{
		const auto t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
		std::tm tm{};
		std::tm* local = std::localtime(&t);
		if(local)
			tm = *local;

		char timebuf[32];
		if(std::strftime(timebuf, sizeof(timebuf), "%Y-%m-%d %H:%M:%S", &tm))
			out += std::format("time: {}\n", timebuf);
	}

	out += "queues:\n";
	for(u32 qi = 0; qi < diag_queue_count; qi++)
	{
		const GPUQueue queue = GPUQueue(qi + 1);
		u64 watermark = 0;
		const bool wm_ok = gpu_diag_queue_watermark(queue, watermark);

		if(wm_ok)
			out += std::format("  {}: completed timeline {:#x}\n", gpu_diag_queue_name(queue), watermark);
		else
			out += std::format("  {}: completion unknown (watermark query failed)\n", gpu_diag_queue_name(queue));

		std::vector<const submit_record*> pending;
		for(const auto& rec : diag_records[qi])
		{
			if(rec.seq == 0)
				continue;
			if(wm_ok && rec.timeline <= watermark)
				continue;

			pending.push_back(&rec);
		}

		std::sort(pending.begin(), pending.end(), [](const submit_record* lhs, const submit_record* rhs)
		{
			return lhs->seq < rhs->seq;
		});

		if(pending.empty())
		{
			out += "    no pending submits\n";
			continue;
		}

		const auto now = diag_clock::now();
		for(const auto* rec : pending)
		{
			const auto age = std::chrono::duration_cast<std::chrono::milliseconds>(now - rec->submitted).count();
			out += std::format("    #{} timeline {:#x} age {} ms label '{}'\n",
				rec->seq, rec->timeline, age, rec->label[0] ? rec->label : "(unlabeled)");
		}
	}

	if(diag_report_hook)
	{
		out += "renderer context:\n";
		diag_report_hook(out);
	}
	else
		out += "no report hook registered; pass/timestamp details unavailable\n";
}

const char* gpu_diag_queue_name(GPUQueue queue)
{
	switch(queue)
	{
	case GPU_QUEUE_GRAPHICS:	return "graphics";
	case GPU_QUEUE_COMPUTE:		return "compute";
	case GPU_QUEUE_TRANSFER:	return "transfer";
	default:					return "invalid";
	}
}

void gpu_diag_record_submit(GPUQueue queue, u64 timeline, std::string_view label)
{
	if(queue <= GPU_QUEUE_INVALID || queue > GPU_QUEUE_TRANSFER)
		return;

	const u32 qi = diag_queue_index(queue);
	auto& rec = diag_records[qi][diag_record_write[qi]++ % diag_ring_size];
	rec.timeline = timeline;
	rec.seq = ++diag_submit_seq;
	rec.queue = queue;
	rec.submitted = diag_clock::now();

	const size_t len = std::min(label.size(), sizeof(rec.label) - 1);
	std::memcpy(rec.label, label.data(), len);
	rec.label[len] = '\0';
}

void gpu_diag_check_stalls()
{
	const auto now = diag_clock::now();
	if(now - diag_last_stall_check < diag_stall_check_interval)
		return;

	diag_last_stall_check = now;

	for(u32 qi = 0; qi < diag_queue_count; qi++)
	{
		const GPUQueue queue = GPUQueue(qi + 1);
		u64 watermark = 0;
		if(!gpu_diag_queue_watermark(queue, watermark))
			gpu_diag_report(std::format("watermark query failed on {} queue (device lost?)", gpu_diag_queue_name(queue)));

		const submit_record* oldest = nullptr;
		for(const auto& rec : diag_records[qi])
		{
			if(rec.seq == 0 || rec.timeline <= watermark)
				continue;
			if(!oldest || rec.submitted < oldest->submitted)
				oldest = &rec;
		}

		if(oldest && now - oldest->submitted > diag_stall_timeout)
		{
			gpu_diag_report(std::format("{} queue stalled: submit #{} ('{}', timeline {:#x}) pending for {} ms",
				gpu_diag_queue_name(queue),
				oldest->seq,
				oldest->label[0] ? oldest->label : "(unlabeled)",
				oldest->timeline,
				std::chrono::duration_cast<std::chrono::milliseconds>(now - oldest->submitted).count()));
		}
	}
}

[[noreturn]] void gpu_diag_report(std::string reason)
{
	if(diag_in_report)
		panic(std::format("gpu: additional failure while building report: {}", reason));

	diag_in_report = true;

	std::string report;
	diag_build_report(report, reason);

	log::critical("{}", report);

	{
		std::ofstream file("gpu_hang_report.txt", std::ios::trunc);
		if(file)
		{
			file << report;
			log::critical("gpu: full report written to gpu_hang_report.txt");
		}
		else
			log::critical("gpu: failed to write gpu_hang_report.txt");
	}

	panic(std::format("gpu: {}\nsee gpu_hang_report.txt", reason));
}

void gpu_set_report_hook(gpu_report_hook hook)
{
	diag_report_hook = hook;
}

static void diag_dump_state_cmd(cmd_args_t)
{
	std::string report;
	diag_build_report(report, "manual dump (gpu_dump_state)");
	log::info("{}", report);
}

static cmd_t diag_dump_cmd
{
	.name = "gpu_dump_state",
	.callback = diag_dump_state_cmd
};

static void diag_test_hang_cmd(cmd_args_t)
{
	gpu_wait_queue(GPU_QUEUE_GRAPHICS, ~0ull);
}

static cmd_t diag_test_hang
{
	.name = "gpu_test_hang",
	.callback = diag_test_hang_cmd
};

void gpu_diagnostics_init()
{
	cmd_register(&diag_dump_cmd);
	cmd_register(&diag_test_hang);
	diag_last_stall_check = diag_clock::now();
}

void gpu_diagnostics_shutdown()
{
	diag_report_hook = nullptr;
	diag_in_report = false;

	for(auto& queue_records : diag_records)
		for(auto& rec : queue_records)
			rec = {};

	diag_record_write = {};
	diag_submit_seq = 0;
}

}
