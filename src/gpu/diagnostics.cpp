#include "diagnostics.hpp"

#include <penumbra/cmd.h>
#include <penumbra/config.h>
#include <penumbra/log.h>
#include <penumbra/fmt.h>

//#include <time.h>

namespace penumbra
{

constexpr u32 diag_ring_size = 64;
constexpr u32 diag_queue_count = 3;
constexpr u32 diag_stall_timeout_ns = ns_from_ms(2000);
constexpr u32 diag_stall_check_interval_ns = ns_from_ms(100);

struct submit_record
{
	u64 timeline{0};
	u64 seq{0};
	GPUQueue queue{GPU_QUEUE_INVALID};
	u64 submitted{};
	String label{};
};

static submit_record diag_records[diag_ring_size][diag_queue_count];
static u32 diag_record_write[diag_queue_count];
static u64 diag_submit_seq = 0;

static gpu_report_hook diag_report_hook = nullptr;
static bool diag_in_report = false;
static u64 diag_last_stall_check_ns{};

static constexpr u32 diag_queue_index(GPUQueue queue)
{
	return u32(queue) - 1u;
}

static String diag_build_report(Arena* arena, String reason)
{
	auto sb = str_builder_init(arena, 1024);

	str_builder_appendf(&sb, "GPU report: " STR_PRI "\n", STR_FMT(reason));
	str_builder_appendf(&sb, "Device: " STR_PRI "\n", STR_FMT(gpu_get_properties().device_name));

	/*
	{
		const auto t = static_cast<time_t>(sec_from_ns(time_ns()));
		tm tm_time{};
		tm* local = localtime(&t);
		if(local)
			tm_time = *local;

		char timebuf[32];
		if(strftime(timebuf, sizeof(timebuf), "%Y-%m-%d %H:%M:%S", &tm_time))
			str_builder_appendf(&sb, "Time: %s\n", timebuf);
	}*/

	str_builder_appendf(&sb, "Queues:\n");
	for(u32 qi = 0; qi < diag_queue_count; qi++)
	{
		const GPUQueue queue = GPUQueue(qi + 1);
		u64 watermark = 0;
		const bool wm_ok = gpu_diag_queue_watermark(queue, watermark);

		auto qname = gpu_diag_queue_name(queue);
		if(wm_ok)
			str_builder_appendf(&sb, "  " STR_PRI ": completed timeline %llx\n", STR_FMT(qname), watermark);
		else
			str_builder_appendf(&sb, "  " STR_PRI ": completion unknown (watermark query failed)\n", STR_FMT(qname));

		auto pending = array_init<const submit_record*>(arena, diag_ring_size); 
		for(const auto& rec : diag_records[qi])
		{
			if(rec.seq == 0)
				continue;
			if(wm_ok && rec.timeline <= watermark)
				continue;

			array_push(&pending, &rec);
		}

		slice_sort<const submit_record*>(pending, [](const submit_record* lhs, const submit_record* rhs)
		{
			return lhs->seq < rhs->seq;
		});

		if(!pending.len)
		{
			str_builder_appendf(&sb, "    no pending submits\n");
			continue;
		}

		const auto now = time_ns();
		for(const auto* rec : pending)
		{
			auto label = rec->label.len ? rec->label : "(unlabeled)";
			const auto age = ms_from_ns(now - rec->submitted);
			str_builder_appendf(&sb, "    #%zu timeline %llx age %.2f ms label '" STR_PRI "'\n",
				rec->seq, rec->timeline, age, STR_FMT(label));	
		}
	}

	if(diag_report_hook)
	{
		str_builder_appendf(&sb, "renderer context:\n");
		diag_report_hook(&sb);
	}
	else
		str_builder_appendf(&sb, "no report hook registered; pass/timestamp details unavailable\n");

	return str_builder_commit(&sb);
}

String gpu_diag_queue_name(GPUQueue queue)
{
	switch(queue)
	{
	case GPU_QUEUE_GRAPHICS:	return "graphics";
	case GPU_QUEUE_COMPUTE:		return "compute";
	case GPU_QUEUE_TRANSFER:	return "transfer";
	default:					return "invalid";
	}
}

void gpu_diag_record_submit(GPUQueue queue, u64 timeline, String label)
{
	if(queue <= GPU_QUEUE_INVALID || queue > GPU_QUEUE_TRANSFER)
		return;

	const u32 qi = diag_queue_index(queue);
	auto& rec = diag_records[qi][diag_record_write[qi]++ % diag_ring_size];
	rec.timeline = timeline;
	rec.seq = ++diag_submit_seq;
	rec.queue = queue;
	rec.submitted = time_ns();
	rec.label = label;
}

void gpu_diag_check_stalls()
{
	const auto now = time_ns();
	if(now - diag_last_stall_check_ns < diag_stall_check_interval_ns)
		return;

	diag_last_stall_check_ns = now;

	for(u32 qi = 0; qi < diag_queue_count; qi++)
	{
		const GPUQueue queue = GPUQueue(qi + 1);
		u64 watermark = 0;
		auto qname = gpu_diag_queue_name(queue);
		if(!gpu_diag_queue_watermark(queue, watermark))
			gpu_diag_report("watermark query failed on " STR_PRI " queue (device lost?)", STR_FMT(qname));

		const submit_record* oldest = nullptr;
		for(const auto& rec : diag_records[qi])
		{
			if(rec.seq == 0 || rec.timeline <= watermark)
				continue;
			if(!oldest || rec.submitted < oldest->submitted)
				oldest = &rec;
		}

		if(oldest && now - oldest->submitted > diag_stall_timeout_ns)
		{
			auto label = oldest->label.len ? oldest->label : "(unlabeled)";
			gpu_diag_report(STR_PRI " queue stalled: submit #%zu ('" STR_PRI "', timeline %llx) pending for %.2f ms",
				STR_FMT(qname),
				oldest->seq,
				STR_FMT(label),
				oldest->timeline,
				ms_from_ns(now - oldest->submitted)
			);
		}
	}
}

[[noreturn]] void gpu_diag_report(const char* fmt, ...)
{
	auto scratch = scratch_get();
	va_list args;
	va_start(args, fmt);
	String reason = str_pushfv(scratch.arena, fmt, args);
	va_end(args);

	if(diag_in_report)
		panic("gpu: could not build report: " STR_PRI, STR_FMT(reason));

	diag_in_report = true;
	auto report = diag_build_report(scratch.arena, reason);

	log_error(STR_PRI, STR_FMT(report));
	panic(STR_PRI, STR_FMT(reason));
}

void gpu_set_report_hook(gpu_report_hook hook)
{
	diag_report_hook = hook;
}

static void diag_dump_state_cmd(cmd_args_t)
{
	auto scratch = scratch_get();

	auto report = diag_build_report(scratch.arena, "manual dump (gpu_dump_state)");
	log_info(STR_PRI, STR_FMT(report));

	scratch_end(scratch);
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
	diag_last_stall_check_ns = time_ns();
}

void gpu_diagnostics_shutdown()
{
	diag_report_hook = nullptr;
	diag_in_report = false;
}

}
