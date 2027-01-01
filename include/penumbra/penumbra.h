#pragma once

#include <penumbra/audio.h>
#include <penumbra/base.h>
#include <penumbra/config.h>
#include <penumbra/cmd.h>
#include <penumbra/cvar.h>
#include <penumbra/gpu.h>
#include <penumbra/hash.h>
#include <penumbra/input.h>
#include <penumbra/input_keys.h>
#include <penumbra/log.h>
#include <penumbra/math.h>
#include <penumbra/physics.h>
#include <penumbra/renderer.h>
#include <penumbra/resource.h>
#include <penumbra/ui.h>
#include <penumbra/vfs.h>
#include <penumbra/window.h>
#include <penumbra/world/manifest.h>

namespace penumbra
{

enum penumbra_subsystem : u32
{
	PENUMBRA_SUBSYSTEM_AUDIO 	= 0x1,
	PENUMBRA_SUBSYSTEM_GPU		= 0x2,
	PENUMBRA_SUBSYSTEM_INPUT	= 0x4,
	PENUMBRA_SUBSYSTEM_PHYSICS 	= 0x8,
	PENUMBRA_SUBSYSTEM_RENDERER  	= 0x10,
	PENUMBRA_SUBSYSTEM_RESOURCE	= 0x20,
	PENUMBRA_SUBSYSTEM_UI		= 0x40,
	PENUMBRA_SUBSYSTEM_WINDOW	= 0x80,
	PENUMBRA_SUBSYSTEM_ALL 		= 0xFFFFFFFF
};

typedef void (*prepare_update_t)(void* state);
typedef void (*fixed_update_t)(void* state, float dt);
typedef void (*variable_update_t)(void* state, float dt);

struct penumbra_init_config
{
	u32 subsystems{PENUMBRA_SUBSYSTEM_ALL};
	const char* window_title = "penumbra";
};

bool penumbra_init(const penumbra_init_config& cfg);
void penumbra_shutdown();
void penumbra_run(void* state, prepare_update_t pupd, fixed_update_t fupd, variable_update_t vupd);
window_t penumbra_get_window();

}
