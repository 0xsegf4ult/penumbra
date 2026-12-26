#pragma once

#include <penumbra/types.hpp>
#include <expected>
#include <filesystem>
#include <string_view>

namespace penumbra
{

void vfs_init();
void vfs_shutdown();

using vfs_path = std::filesystem::path;

struct vfs_slice
{
	const u8* data;
	u64 size;
	u32 vfs_slot; // 0 - mapped from pkg; >0 - backed by open file 	
};

void vfs_mount(const vfs_path& physical_path);

vfs_slice vfs_open(const vfs_path& path);
vfs_slice vfs_open_by_id(u64 id);
vfs_path vfs_resolve_relative(const vfs_path& source, std::string_view reference);

void vfs_close(vfs_slice file);

}
