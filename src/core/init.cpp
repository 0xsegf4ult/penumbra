#include <penumbra/penumbra.h>
#include <tracy/Tracy.hpp>

#include <math.h>
#include <time.h>

namespace penumbra
{

static u32 subsystems;
static window_t main_window;

static cvar_t fps_limit
{
	.name = "fps_max",
	.type = CVAR_TYPE_INT,
	.int_defv = 120
};

static cvar_t tickrate
{
	.name = "sv_tickrate",
	.type = CVAR_TYPE_INT,
	.int_defv = 60
};

static Arena perm_arena;
static Arena vfs_arena;
static Arena renderer_arena;
static Arena resource_arena;

bool penumbra_init(const penumbra_init_config& cfg)
{
	subsystems = cfg.subsystems;
	if(subsystems & PENUMBRA_SUBSYSTEM_INPUT)
		subsystems |= PENUMBRA_SUBSYSTEM_WINDOW;
	if(subsystems & PENUMBRA_SUBSYSTEM_UI)
		subsystems |= PENUMBRA_SUBSYSTEM_WINDOW | PENUMBRA_SUBSYSTEM_INPUT | PENUMBRA_SUBSYSTEM_GPU;
	if(subsystems & PENUMBRA_SUBSYSTEM_RENDERER)
		subsystems |= PENUMBRA_SUBSYSTEM_WINDOW | PENUMBRA_SUBSYSTEM_INPUT | PENUMBRA_SUBSYSTEM_GPU | PENUMBRA_SUBSYSTEM_RESOURCE | PENUMBRA_SUBSYSTEM_UI;

	arena_init(&perm_arena, "system_arena", 256 * 1024 * 1024);

	log_init(&perm_arena);
	log_info("penumbra git-%s", config::git_hash);

	cvar_register(&fps_limit);
	cvar_register(&tickrate);

	arena_carve(&vfs_arena, &perm_arena, "vfs", 4 * 1024 * 1024);
	vfs_init(&vfs_arena);
	vfs_mount("engine.pkg"); 
	cmd_init();

	if(subsystems & PENUMBRA_SUBSYSTEM_WINDOW)
		wm_init();
	if(subsystems & PENUMBRA_SUBSYSTEM_INPUT)
		input_init(&perm_arena);
	
	if(subsystems & PENUMBRA_SUBSYSTEM_RESOURCE) {
		arena_carve(&resource_arena, &perm_arena, "resource_manager", 32 * 1024 * 1024);
		resource_manager_init(&resource_arena);
	}
	
	if(subsystems & PENUMBRA_SUBSYSTEM_AUDIO)
		audio_init();

	if(subsystems & PENUMBRA_SUBSYSTEM_WINDOW)
		main_window = wm_create_window(cfg.window_title, {1280, 720});

	if(subsystems & PENUMBRA_SUBSYSTEM_RENDERER) {
		arena_carve(&renderer_arena, &perm_arena, "renderer", 32 * 1024 * 1024);
		renderer_init(&renderer_arena, main_window);
	}
	
	if(subsystems & PENUMBRA_SUBSYSTEM_UI) {
		ui::debug_init();
		ui::device_overlay_init();
	}

	if(subsystems & PENUMBRA_SUBSYSTEM_PHYSICS)
		physics_init();

	return true;
}

void penumbra_shutdown()
{
	if(subsystems & PENUMBRA_SUBSYSTEM_RESOURCE)
		resource_manager_shutdown();
	
	if(subsystems & PENUMBRA_SUBSYSTEM_PHYSICS)
		physics_shutdown();

	if(subsystems & PENUMBRA_SUBSYSTEM_RENDERER)
		renderer_shutdown();

	if(subsystems & PENUMBRA_SUBSYSTEM_WINDOW)
		wm_destroy_window(main_window);

	if(subsystems & PENUMBRA_SUBSYSTEM_AUDIO)
		audio_shutdown();

	if(subsystems & PENUMBRA_SUBSYSTEM_WINDOW)
		wm_shutdown();

	vfs_shutdown();
}

static bool should_run()
{
	if(subsystems & PENUMBRA_SUBSYSTEM_WINDOW)
		return !wm_requested_close();

	return true;
}

void penumbra_run(void* state, prepare_update_t pupd, fixed_update_t fupd, variable_update_t vupd)
{
	u64 start = time_ns();
	u64 accumulator = 0;
	const u64 fixed_timestep = static_cast<u64>(1e9 / double(tickrate.int_v));

	cmd_executestring("exec autoexec.cfg");

	while(should_run())
	{
		ZoneScopedN("Main Loop");

		const u64 end = time_ns();
		const u64 frame_time = end - start;
		start = end;
		accumulator += frame_time;

		if(subsystems & PENUMBRA_SUBSYSTEM_RENDERER)
			renderer_next_frame();
		if(subsystems & PENUMBRA_SUBSYSTEM_WINDOW)
			wm_poll_events();
		if(subsystems & PENUMBRA_SUBSYSTEM_INPUT)
			input_poll();

		pupd(state);

		while(accumulator >= fixed_timestep)
		{
			ZoneScopedN("Fixed Update");
			fupd(state, fixed_timestep * 1e-9f);
			if(subsystems & PENUMBRA_SUBSYSTEM_PHYSICS)
				physics_world_simulate(fixed_timestep * 1e-9f, 4);

			accumulator -= fixed_timestep;
		}

		{
			ZoneScopedN("VRR Update");
			vupd(state, frame_time * 1e-9f);
		}

		if(subsystems & PENUMBRA_SUBSYSTEM_RENDERER)
			renderer_process_frame(frame_time * 1e-9);

		if(fps_limit.int_v > 0) {
			const u64 vrr_timestep = static_cast<u64>(1e9 / f64(fps_limit.int_v));
			const u64 deadline = start + vrr_timestep;
			u64 now = time_ns();
			if(now < deadline) {
				ZoneScopedN("sleep");
				static f64 estimate = 5e-3;
				static f64 mean = 5e-3;
				static f64 m2 = 0;
				static s64 count = 1;
				
				struct timespec slp = {0, 1000000};
				while(f64(deadline - now) * 1e-9 > estimate) {
					const u64 slp_start = time_ns();
					nanosleep(&slp, nullptr);
					now = time_ns();

					const f64 observed = f64(now - slp_start) * 1e-9;
					++count;
					const f64 delta = observed - mean;
					mean += delta / count;
					m2 += delta * (observed - mean);
					const f64 stddev = sqrt(m2 / (count - 1));
					estimate = mean + stddev;

					if(now >= deadline) break;
				}

				while(time_ns() < deadline) {
					__builtin_ia32_pause();
				}
			}
		}

		heap_stats_frame_mark();
		FrameMark;
	}

	if(subsystems & PENUMBRA_SUBSYSTEM_GPU)
		gpu_wait_idle();
}

window_t penumbra_get_window()
{
	return main_window;
}

}
