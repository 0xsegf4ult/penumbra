#pragma once

#include <penumbra/resource_id.hpp>
#include <penumbra/resource_format.hpp>
#include <penumbra/vfs.hpp>
#include <penumbra/types.hpp>

#include <cstddef>
#include <span>
#include <string>

namespace penumbra
{

using resource_load_fn = bool (*)(
	u32 index,
	const format::resource_view& view,
	std::span<const ResourceID> dependencies,
	u8* out_buffer);
using resource_unload_fn = void (*)(u32 index, u8* data);

void resource_manager_init();
void resource_manager_shutdown();

void resource_manager_register_pool(resource_type type, u32 stride, u32 capacity, resource_load_fn load_fn, resource_unload_fn unload_fn);

ResourceID resource_manager_create(resource_type type, const u8* data);
ResourceID resource_manager_load(const vfs_path& path);
ResourceID resource_manager_load_by_id(u64 id);
void resource_manager_unload(ResourceID rid);
u8* resource_manager_get(ResourceID rid, resource_type type);

}
