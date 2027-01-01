#pragma once

#include <penumbra/base.h>

namespace penumbra {

enum cvar_type {
	CVAR_TYPE_INT,
	CVAR_TYPE_FLOAT,
	CVAR_TYPE_STRING
};

struct cvar_t {
	String name;
	cvar_type type;

	union {
		s32 int_defv;
		f32 float_defv;
		String string_defv;
	};

	union {
		s32 int_v;
		f32 float_v;
		Slice<char> string_v;
	};

	void (*callback)(cvar_t* cvar){nullptr};

	cvar_t* next{nullptr};
};


void cvar_register(cvar_t* cvar);
cvar_t* cvar_get(String name);
void cvar_set(cvar_t* cvar, u64 value);
void cvar_set_string(cvar_t* cvar, String str);

}
