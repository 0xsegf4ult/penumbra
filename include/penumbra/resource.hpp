#pragma once

#include <penumbra/resource_id.hpp>
#include <penumbra/vfs.hpp>
#include <penumbra/types.hpp>

#include <string>
#include <span>

namespace penumbra
{

constexpr u32 RESOURCE_MAGIC = 0x53455250;
constexpr u16 RESOURCE_VERSION = 1;

struct resource_header
{
	u32 magic; // PRES
	u16 version;
	resource_type type;
	u16 flags;
	u16 header_size;
	u32 payload_size;
	u32 raw_size;
	u32 checksum;
	u64 padding;
};

void resource_manager_init();
void resource_manager_shutdown();

typedef bool (*resource_load_fn)(u32 index, const u8* hdr, size_t hdr_size, const u8* data, size_t data_size, u8* out_buffer);
typedef void (*resource_unload_fn)(u32 index, u8* data);

void resource_manager_register_pool(resource_type type, u32 stride, u32 capacity, resource_load_fn load_fn, resource_unload_fn unload_fn);

ResourceID resource_manager_create(resource_type type, const u8* data);
ResourceID resource_manager_load(const vfs_path& path);
ResourceID resource_manager_load_by_id(u64 id);
void resource_manager_unload(ResourceID rid);
u8* resource_manager_get(ResourceID rid, resource_type type);

}
