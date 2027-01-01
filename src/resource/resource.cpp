#include <penumbra/resource.h>
#include <penumbra/hash.h>
#include <penumbra/log.h>
#include <penumbra/fmt.h>
#include <penumbra/base.h>
#include <penumbra/vfs.h>
#include <penumbra/resource_format.h>


namespace penumbra {

enum resource_state {
	RESOURCE_STATE_INVALID,
	RESOURCE_STATE_READY
};

struct resource_data {
	u32 state;
	u32 refcount;
	u16 generation;
	u16 reserved;
	u32 next_free;
};

struct resource_pool {
	Arena arena;
	resource_data* common;
	u8* data;

	u32 stride;
	u32 capacity;
	u32 free_head;

	resource_load_fn on_load;
	resource_unload_fn on_unload;
};

struct path_cache_entry {
	u64 key;
	ResourceID rid;
};

struct resource_context {
	Arena* arena;
	Array<path_cache_entry> pathid_cache;
	Array<String> loading_paths;
	resource_pool pools[RESOURCE_TYPE_COUNT];
};

static resource_context* context = nullptr;

static usize path_cache_find(u64 key) {
	for(usize i = 0; i < context->pathid_cache.len; i++) {
		if(context->pathid_cache[i].key == key)
			return i;
	}

	return STR_NPOS;
}

static void path_cache_erase_at(usize index)
{
	usize last = context->pathid_cache.len - 1;
	if(index != last)
		context->pathid_cache[index] = context->pathid_cache[last];
	context->pathid_cache.len = last;
}

static void path_cache_set(u64 key, ResourceID rid)
{
	const usize index = path_cache_find(key);
	if(index != STR_NPOS) {
		context->pathid_cache[index].rid = rid;
		return;
	}

	array_push(&context->pathid_cache, path_cache_entry{key, rid});
}

static bool loading_path_contains(String path)
{
	for(usize i = 0; i < context->loading_paths.len; i++) {
		if(context->loading_paths[i] == path)
			return true;
	}

	return false;
}

static bool pool_slot_valid(resource_type type, ResourceID rid)
{
	if(rid == 0 || type >= RESOURCE_TYPE_COUNT || resource_id_type(rid) != type)
		return false;

	const auto& pool = context->pools[type];
	const u32 handle = resource_id_handle(rid);
	if(handle == 0 || handle >= pool.capacity || !pool.common)
		return false;

	const auto& slot = pool.common[handle];
	return slot.generation == resource_id_generation(rid) && slot.state == RESOURCE_STATE_READY;
}

void resource_manager_init(Arena* arena)
{
	context = arena_push<resource_context>(arena);
	context->arena = arena;

	context->pathid_cache = array_init<path_cache_entry>(context->arena, 64);
	context->loading_paths = array_init<String>(context->arena, 16);
}

void resource_manager_shutdown()
{
	for(u32 i = 0; i < RESOURCE_TYPE_COUNT; i++) {
		auto& pool = context->pools[i];
		if(!pool.common || !pool.data)
			continue;

		if(pool.on_unload) {
			for(u32 res = 1; res < pool.capacity; res++) {
				auto& slot = pool.common[res];
				if(slot.state != RESOURCE_STATE_READY)
					continue;

				slot.state = RESOURCE_STATE_INVALID;
				slot.refcount = 0;
				slot.generation++;
				if(slot.generation == 0)
					slot.generation = 1;

				pool.on_unload(res, Slice<u8>{pool.data + static_cast<usize>(res) * pool.stride, pool.stride});
			}
		}

		pool.common = nullptr;
		pool.data = nullptr;
	}
}

ResourceID resource_manager_create(resource_type type, Slice<const u8> data)
{
	if(type >= RESOURCE_TYPE_COUNT)
		return 0;

	auto& pool = context->pools[type];
	if(!pool.common || !pool.data || data.len < pool.stride)
		return 0;

	const u32 idx = pool.free_head;
	if(idx == 0)
		return 0;

	resource_data& slot = pool.common[idx];
	pool.free_head = slot.next_free;
	slot.refcount = 1;
	slot.state = RESOURCE_STATE_READY;

	if(pool.stride)
		memcpy(pool.data + static_cast<usize>(idx) * pool.stride, data.data, pool.stride);
	return resource_id_new(type, slot.generation, idx);
}

namespace
{

ResourceID rm_load_resource(
	String loading_key,
	u64 cache_key,
	bool store_cache,
	String source_path,
	vfs_slice file)
{
	const String source_string = source_path;

	if(loading_path_contains(loading_key)) {
		log_error("resource: cyclic dependency while loading [" STR_PRI "]", STR_FMT(source_string));
		return 0;
	}

	array_push(&context->loading_paths, loading_key);

	auto scratch = scratch_get();
	Array<ResourceID> dependency_ids = array_init<ResourceID>(scratch.arena, 0);

	auto fail = [&]() -> ResourceID
	{
		for(usize i = 0; i < dependency_ids.len; i++)
			resource_manager_unload(dependency_ids[i]);

		context->loading_paths.len--;
		scratch_end(scratch);
		return 0;
	};

	format::resource_view view{};
	String error{};
	if(!format::validate_resource({file.data, static_cast<usize>(file.size)}, view, scratch.arena, &error))
	{
		log_error("resource: invalid resource [" STR_PRI "] at [" STR_PRI "]", STR_FMT(error), STR_FMT(source_string));
		return fail();
	}

	const auto dependency_section = view.section(format::RESOURCE_SECTION_DEPENDENCIES);
	if(dependency_section.len != 0) {
		if(dependency_section.len % sizeof(format::dependency_entry) != 0) {
			log_error("resource: malformed dependency table");
			return fail();
		}

		const auto strings = view.section(format::RESOURCE_SECTION_STRINGS);
		const usize count = dependency_section.len / sizeof(format::dependency_entry);

		for(usize i = 0; i < count; i++) {
			format::dependency_entry entry{};
			memcpy(&entry, dependency_section.data + i * sizeof(entry), sizeof(entry));

			if(entry.kind != format::ref_kind::path) {
				log_error("resource: unsupported dependency reference kind %u", static_cast<u32>(entry.kind));
				return fail();
			}

			if(entry.expected_type >= RESOURCE_TYPE_COUNT) {
				log_error("resource: invalid dependency type %u", entry.expected_type);
				return fail();
			}

			if(entry.path_length == 0 || entry.path_offset > strings.len || entry.path_length > strings.len - entry.path_offset) {
				log_error("resource: dependency path is out of range");
				return fail();
			}

			const String relative{reinterpret_cast<const char*>(strings.data + entry.path_offset), entry.path_length};
			const String resolved = vfs_resolve_relative(scratch.arena, source_path, relative);
			if(resolved.len == 0) {
				log_error("resource: failed to resolve dependency path [" STR_PRI "]", STR_FMT(relative));
				return fail();
			}

			ResourceID rid = resource_manager_load(resolved);
			if(!rid || !pool_slot_valid(static_cast<resource_type>(entry.expected_type), rid)) {
				log_error("resource: failed to load dependency [" STR_PRI "] for [" STR_PRI "]", STR_FMT(relative), STR_FMT(source_string));
				if(rid)
					resource_manager_unload(rid);
				return fail();
			}
			array_push(&dependency_ids, rid);
		}
	}

	auto& pool = context->pools[view.header.type];
	const u32 idx = pool.free_head;
	if(idx == 0 || !pool.on_load) {
		log_error("resource: out of pool memory for resource type %u", static_cast<u32>(view.header.type));
		return fail();
	}

	resource_data& slot = pool.common[idx];
	pool.free_head = slot.next_free;
	slot.next_free = 0;
	slot.refcount = 0;
	slot.state = RESOURCE_STATE_INVALID;

	Slice<u8> out_buffer{pool.data + static_cast<usize>(idx) * pool.stride, pool.stride};
	const Slice<const ResourceID> dependencies{dependency_ids.data, dependency_ids.len};
	bool loaded = pool.on_load(idx, view, dependencies, out_buffer);
	if(!loaded) {
		log_error("resource: loader rejected [" STR_PRI "]", STR_FMT(source_string));
		slot.next_free = pool.free_head;
		pool.free_head = idx;
		return fail();
	}

	slot.refcount = 1;
	slot.state = RESOURCE_STATE_READY;

	const ResourceID rid = resource_id_new(view.header.type, slot.generation, idx);
	if(store_cache)
		path_cache_set(cache_key, rid);

	context->loading_paths.len--;
	scratch_end(scratch);
	return rid;
}

}

ResourceID resource_manager_load(String path)
{
	const String path_string = path;
	const u64 key = fnv1a_hash(path_string);

	const usize cached_index = path_cache_find(key);
	if(cached_index != STR_NPOS) {
		const ResourceID cached = context->pathid_cache[cached_index].rid;
		const resource_type type = resource_id_type(cached);
		if(pool_slot_valid(type, cached)) {
			context->pools[type].common[resource_id_handle(cached)].refcount++;
			return cached;
		}

		path_cache_erase_at(cached_index);
	}

	vfs_slice file = vfs_open(path);
	if(!file.data) {
		log_error("resource: failed to open " STR_PRI, STR_FMT(path_string));
		return 0;
	}

	const ResourceID rid = rm_load_resource(path, key, true, path, file);
	vfs_close(file);
	return rid;
}

ResourceID resource_manager_load_by_id(u64 id)
{
	vfs_slice file = vfs_open_by_id(id);
	if(!file.data)
		return 0;

	char key_buffer[64];
	const int key_len = stbsp_snprintf(key_buffer, sizeof(key_buffer), "package:%llu", static_cast<unsigned long long>(id));
	const String loading_key{key_buffer, key_len > 0 ? static_cast<usize>(key_len) : 0};
	const String source_path{};

	const ResourceID rid = rm_load_resource(loading_key, 0, false, source_path, file);
	vfs_close(file);
	return rid;
}

void resource_manager_unload(ResourceID rid)
{
	const auto type = resource_id_type(rid);
	const u32 handle = resource_id_handle(rid);
	if(type >= RESOURCE_TYPE_COUNT)
		return;

	auto& pool = context->pools[type];
	if(!pool.common || !handle || handle >= pool.capacity)
		return;

	auto& slot = pool.common[handle];
	if(slot.generation != resource_id_generation(rid) || slot.state != RESOURCE_STATE_READY)
		return;

	if(slot.refcount > 1) {
		slot.refcount--;
		return;
	}

	slot.state = RESOURCE_STATE_INVALID;
	slot.refcount = 0;
	slot.generation++;
	if(slot.generation == 0)
		slot.generation = 1;

	if(pool.on_unload)
		pool.on_unload(handle, Slice<u8>{pool.data + static_cast<usize>(handle) * pool.stride, pool.stride});

	slot.next_free = pool.free_head;
	pool.free_head = handle;
}

u8* resource_manager_get(ResourceID rid, resource_type type)
{
	if(type >= RESOURCE_TYPE_COUNT)
		return nullptr;

	const auto r_type = resource_id_type(rid);
	if(!rid || r_type != type)
		return nullptr;

	const u32 handle = resource_id_handle(rid);
	auto& pool = context->pools[type];
	if(!pool.common || !handle || handle >= pool.capacity)
		return nullptr;

	auto& slot = pool.common[handle];
	if(slot.generation != resource_id_generation(rid) || slot.state != RESOURCE_STATE_READY)
		return nullptr;

	return pool.data + static_cast<usize>(handle) * pool.stride;
}

void resource_manager_register_pool(resource_type type, u32 stride, u32 capacity, resource_load_fn load_fn, resource_unload_fn unload_fn)
{
	if(type >= RESOURCE_TYPE_COUNT || capacity == 0 || stride == 0)
		return;

	auto& pool = context->pools[type];
	pool.common = nullptr;
	pool.data = nullptr;

	pool.stride = stride;
	pool.capacity = capacity;
	pool.on_load = load_fn;
	pool.on_unload = unload_fn;
	pool.free_head = (capacity > 1) ? 1 : 0;

	const usize common_size = sizeof(resource_data) * static_cast<usize>(capacity);
	const usize data_size = static_cast<usize>(stride) * static_cast<usize>(capacity);
	arena_carve(&pool.arena, context->arena, "resource_pool", common_size + data_size);
	pool.common = arena_push<resource_data>(&pool.arena, capacity);
	pool.data = arena_push<u8>(&pool.arena, data_size);

	for(u32 i = 0; i < capacity; i++) {
		pool.common[i].generation = 1;
		pool.common[i].state = RESOURCE_STATE_INVALID;
		pool.common[i].next_free = (i > 0 && i + 1 < capacity) ? (i + 1) : 0;
	}
}

}
