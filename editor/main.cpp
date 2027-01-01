#include <penumbra/penumbra.h>

#include <core.hpp>
#include <world/state.hpp>

#include <tracy/Tracy.hpp>

using namespace penumbra;

static cvar_t fps_limit
{
	.name = "fps_max",
	.type = CVAR_TYPE_INT,
	.int_defv = 120,
	.int_v = 120
};

static cvar_t tickrate
{
	.name = "sv_tickrate",
	.type = CVAR_TYPE_INT,
	.int_defv = 60,
	.int_v = 60
};

static void prepare_update(void* state)
{
}

static void call_fupd(void* state, float dt)
{
	((Editor*)state)->fixed_update(dt);
}

static void call_vupd(void* state, float dt)
{
	((Editor*)state)->variable_update(dt);
}

int main(int argc, const char** argv)
{
	penumbra_init({.window_title = "penumbra_editor"});
	vfs_mount("common.pkg");

	Arena arena{};
	arena_init(&arena, "editor", 32 * 1024 * 1024);

	{
		WorldState world_state{&arena};
		Editor editor{penumbra_get_window(), &world_state, &arena, argc, argv};

		penumbra_run(&editor, prepare_update, call_fupd, call_vupd);
	}

	arena_free(&arena);
	penumbra_shutdown();
}
