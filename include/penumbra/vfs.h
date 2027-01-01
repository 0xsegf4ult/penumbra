#pragma once

#include <penumbra/base.h>

namespace penumbra {

void vfs_init(Arena* arena);
void vfs_shutdown();

struct vfs_slice {
	const u8* data;
	u64 size;
	u32 vfs_slot; // 0 - mapped from pkg; >0 - backed by open file
};

void vfs_mount(String physical_path);

vfs_slice vfs_open(String path);
vfs_slice vfs_open_by_id(u64 id);
String vfs_resolve_relative(Arena* arena, String source, String reference);
String vfs_path_stem(Arena* arena, String path);

void vfs_close(vfs_slice file);

}
