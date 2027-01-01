#pragma once

#include <penumbra/base.h>

namespace penumbra {

using cmd_args_t = Slice<const String>;

struct cmd_t {
	String name;
	void (*callback)(cmd_args_t args);
	cmd_t* next{nullptr};
};

void cmd_register(cmd_t* cmd);
cmd_t* cmd_get(String name);

typedef void (*cmd_sink_callback)(String data);

void cmd_executestring(String string);
void cmd_executescript(String text);
void cmd_register_output_sink(cmd_sink_callback callback);

void cmd_init();

}
