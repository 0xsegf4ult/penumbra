#pragma once

#include <penumbra/base.h>

namespace penumbra::format
{

constexpr u32 shader_schema_magic = 0x52444853;
constexpr u16 shader_schema_version = 1;

struct shader_meta
{
	u32 magic;
	u32 version;
	u32 stage0_type;
	u32 stage1_type;
	u32 stage0_bytes;
	u32 stage1_bytes;
	u32 pcb_size;
	u32 cbuf_size; 
};

static_assert(sizeof(shader_meta) == 32, "shader_meta layout changed");

}
