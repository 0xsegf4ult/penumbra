#include <penumbra/resource.hpp>
#include <penumbra/hash.hpp>
#include <penumbra/log.h>
#include <penumbra/base.h>
#include <penumbra/vfs.hpp>
#include <penumbra/resource_format.hpp>

#include <algorithm>
#include <cstring>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

using std::memcpy;

namespace penumbra
{

enum resource_state
{
	RESOURCE_STATE_INVALID,
	RESOURCE_STATE_READY
};

struct resource_data
{
	u32 state;
	u32 refcount;
	u16 generation;
	u16 reserved;
	u32 next_free;
};

struct resource_pool
{
	resource_data* common;
	u8* data;

	u32 stride;
	u32 capacity;
	u32 free_head;

	resource_load_fn on_load;
	resource_unload_fn on_unload;
};

struct resource_context
{
	std::unordered_map<u64, ResourceID> pathid_cache;
	std::unordered_set<std::string_view> loading_paths;

	resource_pool pools[RESOURCE_TYPE_COUNT];
};

static resource_context* context = nullptr;

static std::string_view path_generic_view(const vfs_path& path, std::string& storage)
{
#if defined(_WIN32)
	storage = path.generic_string();
	return storage;
#else
	return std::string_view{path.native()};
#endif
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

void resource_manager_init()
{
	context = new resource_context();
}

void resource_manager_shutdown()
{
	for(u32 i = 0; i < RESOURCE_TYPE_COUNT; i++)
	{
		auto& pool = context->pools[i];
		if(!pool.common || !pool.data)
			continue;

		if(pool.on_unload)
		{
			for(u32 res = 1; res < pool.capacity; res++)
			{
				auto& slot = pool.common[res];
				if(slot.state != RESOURCE_STATE_READY)
					continue;

				slot.state = RESOURCE_STATE_INVALID;
				slot.refcount = 0;
				slot.generation++;
				if(slot.generation == 0)
					slot.generation = 1;

				pool.on_unload(res, pool.data + static_cast<size_t>(res) * pool.stride);
			}
		}

		delete[] pool.common;
		delete[] pool.data;
	}

	delete context;
	context = nullptr;
}

ResourceID resource_manager_create(resource_type type, const u8* data)
{
	if(!context || type >= RESOURCE_TYPE_COUNT)
		return 0;

	auto& pool = context->pools[type];
	u32 idx = pool.free_head;
	if(idx == 0)
		return 0;

	resource_data& slot = pool.common[idx];
	pool.free_head = slot.next_free;
	slot.refcount = 1;
	slot.state = RESOURCE_STATE_READY;

	if(pool.stride)
		memcpy(pool.data + static_cast<size_t>(idx) * pool.stride, data, pool.stride);
	return resource_id_new(type, slot.generation, idx);
}

namespace
{

ResourceID rm_load_resource(
	std::string_view loading_key,
	u64 cache_key,
	bool store_cache,
	const vfs_path& source_path,
	vfs_slice file)
{
	if(context->loading_paths.contains(loading_key))
	{
		log_error("resource: cyclic dependency while loading [%s]", source_path.string().c_str());
		return 0;
	}

	context->loading_paths.insert(loading_key);

	auto fail = [&]() -> ResourceID
	{
		context->loading_paths.erase(loading_key);
		return 0;
	};

	format::resource_view view{};
	const char* error = nullptr;
	if(!format::validate_resource({file.data, static_cast<size_t>(file.size)}, view, &error))
	{
		log_error("resource: invalid resource [%s]: %s", source_path.string().c_str(), error ? error : "unknown error");
		return fail();
	}

	std::vector<ResourceID> dependency_ids;
	auto release_dependencies = [&]()
	{
		for(ResourceID rid : dependency_ids)
			resource_manager_unload(rid);
		dependency_ids.clear();
	};

	const auto dependency_section = view.section(format::RESOURCE_SECTION_DEPENDENCIES);
	if(!dependency_section.empty())
	{
		if(dependency_section.size() % sizeof(format::dependency_entry) != 0)
		{
			log_error("resource: malformed dependency table");
			return fail();
		}

		const auto strings = view.section(format::RESOURCE_SECTION_STRINGS);
		const size_t count = dependency_section.size() / sizeof(format::dependency_entry);
		dependency_ids.reserve(count);

		for(size_t i = 0; i < count; i++)
		{
			format::dependency_entry entry{};
			memcpy(&entry, dependency_section.data() + i * sizeof(entry), sizeof(entry));

			if(entry.kind != format::ref_kind::path)
			{
				log_error("resource: unsupported dependency reference kind %u", static_cast<u32>(entry.kind));
				release_dependencies();
				return fail();
			}

			if(entry.expected_type >= RESOURCE_TYPE_COUNT)
			{
				log_error("resource: invalid dependency type %u", entry.expected_type);
				release_dependencies();
				return fail();
			}

			if(entry.path_length == 0 || entry.path_offset > strings.size() || entry.path_length > strings.size() - entry.path_offset)
			{
				log_error("resource: dependency path is out of range");
				release_dependencies();
				return fail();
			}

			const std::string_view relative{reinterpret_cast<const char*>(strings.data() + entry.path_offset), entry.path_length};
			const vfs_path resolved = vfs_resolve_relative(source_path, relative);
			if(resolved.empty())
			{
				log_error("resource: failed to resolve dependency path [%s]", relative);
				release_dependencies();
				return fail();
			}

			ResourceID rid = resource_manager_load(resolved);
			if(!rid || !pool_slot_valid(static_cast<resource_type>(entry.expected_type), rid))
			{
				log_error("resource: failed to load dependency [%s] for [%s]", relative, source_path.string().c_str());
				if(rid)
					resource_manager_unload(rid);
				release_dependencies();
				return fail();
			}
			dependency_ids.push_back(rid);
		}
	}

	auto& pool = context->pools[view.header.type];
	u32 idx = pool.free_head;
	if(idx == 0 || !pool.on_load)
	{
		log_error("resource: out of pool memory for resource type %u", static_cast<u32>(view.header.type));
		release_dependencies();
		return fail();
	}

	resource_data& slot = pool.common[idx];
	pool.free_head = slot.next_free;
	slot.next_free = 0;
	slot.refcount = 0;
	slot.state = RESOURCE_STATE_INVALID;

	u8* out_buffer = pool.data + static_cast<size_t>(idx) * pool.stride;
	bool loaded = pool.on_load(idx, view, dependency_ids, out_buffer);
	if(!loaded)
	{
		log_error("resource: loader rejected [%s]", source_path.string().c_str());
		slot.next_free = pool.free_head;
		pool.free_head = idx;
		release_dependencies();
		return fail();
	}

	slot.refcount = 1;
	slot.state = RESOURCE_STATE_READY;

	const ResourceID rid = resource_id_new(view.header.type, slot.generation, idx);
	if(store_cache)
		context->pathid_cache[cache_key] = rid;

	context->loading_paths.erase(loading_key);
	return rid;
}

}

ResourceID resource_manager_load(const vfs_path& path)
{
	if(!context)
		return 0;

	std::string path_storage;
	const std::string_view path_view = path_generic_view(path, path_storage);
	const u64 key = fnv1a_hash(path_view);

	if(auto it = context->pathid_cache.find(key); it != context->pathid_cache.end())
	{
		const ResourceID cached = it->second;
		const resource_type type = resource_id_type(cached);
		if(pool_slot_valid(type, cached))
		{
			context->pools[type].common[resource_id_handle(cached)].refcount++;
			return cached;
		}

		context->pathid_cache.erase(it);
	}

	vfs_slice file = vfs_open(path);
	if(!file.data)
	{
		log_error("resource: failed to open %s", path_view);
		return 0;
	}

	const std::string loading_key(path_view);
	const ResourceID rid = rm_load_resource(loading_key, key, true, path, file);
	vfs_close(file);
	return rid;
}

ResourceID resource_manager_load_by_id(u64 id)
{
	if(!context)
		return 0;

	vfs_slice file = vfs_open_by_id(id);
	if(!file.data)
		return 0;

	std::string loading_key = std::to_string(id);
	const ResourceID rid = rm_load_resource(loading_key, 0, false, vfs_path{}, file);
	vfs_close(file);
	return rid;
}

void resource_manager_unload(ResourceID rid)
{
	if(!context)
		return;

	const auto type = resource_id_type(rid);
	u32 handle = resource_id_handle(rid);
	if(type >= RESOURCE_TYPE_COUNT)
		return;

	auto& pool = context->pools[type];
	if(!pool.common || !handle || handle >= pool.capacity)
		return;

	auto& slot = pool.common[handle];
	if(slot.generation != resource_id_generation(rid) || slot.state != RESOURCE_STATE_READY)
		return;

	if(slot.refcount > 1)
	{
		slot.refcount--;
		return;
	}

	slot.state = RESOURCE_STATE_INVALID;
	slot.refcount = 0;
	slot.generation++;
	if(slot.generation == 0)
		slot.generation = 1;

	if(pool.on_unload)
		pool.on_unload(handle, pool.data + static_cast<size_t>(handle) * pool.stride);

	slot.next_free = pool.free_head;
	pool.free_head = handle;
}

u8* resource_manager_get(ResourceID rid, resource_type type)
{
	if(!context || type >= RESOURCE_TYPE_COUNT)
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

	return pool.data + static_cast<size_t>(handle) * pool.stride;
}

void resource_manager_register_pool(resource_type type, u32 stride, u32 capacity, resource_load_fn load_fn, resource_unload_fn unload_fn)
{
	if(!context || type >= RESOURCE_TYPE_COUNT || capacity == 0 || stride == 0)
		return;

	auto& pool = context->pools[type];
	if(pool.common)
	{
		delete[] pool.common;
		delete[] pool.data;
	}

	pool.stride = stride;
	pool.capacity = capacity;
	pool.on_load = load_fn;
	pool.on_unload = unload_fn;
	pool.free_head = (capacity > 1) ? 1 : 0;

	pool.common = new resource_data[capacity]();
	pool.data = new u8[static_cast<size_t>(capacity) * stride]();

	for(u32 i = 0; i < capacity; i++)
	{
		pool.common[i].generation = 1;
		pool.common[i].state = RESOURCE_STATE_INVALID;
		pool.common[i].next_free = (i > 0 && i + 1 < capacity) ? (i + 1) : 0;
	}
}

}
