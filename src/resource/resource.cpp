#include <penumbra/resource.hpp>
#include <penumbra/panic.hpp>
#include <penumbra/hash.hpp>
#include <penumbra/log.hpp>
#include <penumbra/types.hpp>
#include <penumbra/vfs.hpp>

#include <algorithm>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <unordered_map>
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
	u32 generation;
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
	std::vector<resource_data> resources;
	std::unordered_map<u64, ResourceID> pathid_cache;
	
	resource_pool pools[RESOURCE_TYPE_COUNT];
};

static resource_context* context = nullptr;

void resource_manager_init()
{
	context = new resource_context();
}

void resource_manager_shutdown()
{
	for(u32 i = 0; i < RESOURCE_TYPE_COUNT; i++)
	{
		if(context->pools[i].on_unload)
		{
			for(u32 res = 1; res < context->pools[i].capacity; i++)
			{
				if(context->pools[i].common[res].state == RESOURCE_STATE_READY)
				{
					context->pools[i].on_unload(res, context->pools[i].data + ((size_t)res * context->pools[i].stride));
				}
			}
		}
	}

	delete context;
}

ResourceID resource_manager_create(resource_type type, const u8* data)
{
	u32 idx = context->pools[type].free_head;
	if(idx == 0)
		return 0;

	resource_data& slot = context->pools[type].common[idx];
	context->pools[type].free_head = slot.next_free;
	slot.refcount = 1;
	slot.state = RESOURCE_STATE_READY;

	memcpy(context->pools[type].data + ((size_t)idx * context->pools[type].stride), data, context->pools[type].stride);
	return resource_id_new(type, slot.generation, idx);
}

static ResourceID rm_load_internal(u64 id, vfs_slice file)
{
	if(context->pathid_cache.contains(id))
	{
		auto cached = context->pathid_cache[id];
		auto handle = resource_id_handle(cached);
		if(context->pools[resource_id_type(cached)].common[handle].generation == resource_id_generation(cached))
		{
			context->pools[resource_id_type(cached)].common[handle].refcount++;
			return cached;
		}
	}
	
	if(file.size < sizeof(resource_header))
	{
		log::error("resource: assetID[{}] malformed header", id);
		return 0;
	}
	
	const auto* header = reinterpret_cast<const resource_header*>(file.data);
	if(header->magic != RESOURCE_MAGIC || header->version != RESOURCE_VERSION || header->type >= RESOURCE_TYPE_COUNT || header->header_size < sizeof(resource_header) || file.size < header->header_size + header->raw_size)
	{
		log::error("resource: assetID[{}] invalid resource", id);
		return 0;
	}

	const u8* sub_hdr = file.data + sizeof(resource_header);
	size_t sub_hdr_size = header->header_size - sizeof(resource_header);
	const u8* blob = file.data + header->header_size;
	size_t blob_size = header->payload_size;

	u32 idx = context->pools[header->type].free_head;
	if(idx == 0)
	{
		log::error("resource: out of pool memory");
		return 0;
	}

	resource_data& slot = context->pools[header->type].common[idx];
	context->pools[header->type].free_head = slot.next_free;
	slot.refcount = 1;
       	slot.state = RESOURCE_STATE_READY;	

	context->pools[header->type].on_load(idx, sub_hdr, sub_hdr_size, blob, blob_size, context->pools[header->type].data + ((size_t)idx * context->pools[header->type].stride));

	return resource_id_new(header->type, slot.generation, idx);
}

ResourceID resource_manager_load(const vfs_path& path)
{
	vfs_slice data = vfs_open(path);
	if(!data.data)
	{
		log::error("resource: failed to open {}", path.string());
		return {};
	}

	auto rid = rm_load_internal(fnv1a_hash(path.string()), data);

	vfs_close(data);
	return rid;
}

ResourceID resource_manager_load_by_id(u64 id)
{
	vfs_slice data = vfs_open_by_id(id);
	if(!data.data)
		return {};

	return rm_load_internal(id, data);
}

void resource_manager_unload(ResourceID rid)
{
	auto type = resource_id_type(rid);
	u32 handle = resource_id_handle(rid);
	if(!handle || type >= RESOURCE_TYPE_COUNT || context->pools[type].capacity <= handle)
		return;

	auto& slot = context->pools[type].common[handle];
	if(slot.generation == resource_id_generation(rid))
	{
		if(slot.refcount > 1)
			slot.refcount--;
		else if(slot.refcount == 1 && slot.state != RESOURCE_STATE_INVALID)
		{
			if(context->pools[type].on_unload)
				context->pools[type].on_unload(handle, context->pools[type].data + ((size_t)handle * context->pools[type].stride));

			slot.state = RESOURCE_STATE_INVALID;
			slot.refcount = 0;
			slot.generation++;
			slot.next_free = context->pools[type].free_head;
			context->pools[type].free_head = handle;
		}
	}
}

u8* resource_manager_get(ResourceID rid, resource_type type)
{
	auto r_type = resource_id_type(rid);
	PENUMBRA_ASSERT(r_type == type);
	u32 handle = resource_id_handle(rid);
	if(!handle || type >= RESOURCE_TYPE_COUNT || context->pools[type].capacity <= handle)
		return nullptr;

	auto& slot = context->pools[type].common[handle];
	if(slot.generation != resource_id_generation(rid) || slot.state != RESOURCE_STATE_READY)
		return nullptr;

	return context->pools[type].data + ((size_t)handle * context->pools[type].stride);
}

void resource_manager_register_pool(resource_type type, u32 stride, u32 capacity, resource_load_fn load_fn, resource_unload_fn unload_fn)
{
	context->pools[type].stride = stride;
	context->pools[type].capacity = capacity;
	context->pools[type].on_load = load_fn;
	context->pools[type].on_unload = unload_fn;

	context->pools[type].free_head = (capacity > 1) ? 1 : 0;

	context->pools[type].common = new resource_data[capacity];
	context->pools[type].data = new u8[capacity * stride];

	for(u32 i = 1; i < capacity; i++)
	{
		context->pools[type].common[i].generation = 1;
		context->pools[type].common[i].state = RESOURCE_STATE_INVALID;
		context->pools[type].common[i].next_free = (i + 1 < capacity) ? (i + 1) : 0;
	}
}

/*
ResourceID resource_manager_load_animation(const vfs_path& path)
{
	auto phash = fnv::hash(path.c_str());
	if(context->animation_cache.contains(phash))
		return context->animation_cache[phash];

	auto file = vfs_open(path, VFS_ACCESS_READ);
	if(file < 0)
	{
		log::error("resource_manager: loading animation [{}] failed: could not open file", path.string());
		return ResourceID{};
	}

	const auto* pdata = vfs_map(file);
	const auto* header = reinterpret_cast<const AnimationFileFormat::Header*>(pdata);

	if(header->magic != AnimationFileFormat::fmt_magic || header->vmajor != AnimationFileFormat::fmt_major)
	{
		log::error("resource_manager: loading animation [{}] failed: invalid file", path.string());
		vfs_close(file);
		return ResourceID{};
	}

	animation_resource anim;
	anim.name = path.filename().string();
	anim.channels.resize(header->channel_count);
	anim.start_time = std::numeric_limits<float>::max();
	anim.end_time = 0.0f;
		

	const auto* chan_table = reinterpret_cast<const AnimationFileFormat::Channel*>(pdata + header->channel_table_offset);
	for(u32 i = 0; i < header->channel_count; i++)
	{
		anim_channel& chn = anim.channels[i];
		chn.timestamps.resize(chan_table[i].keyframe_count);
		chn.bone = chan_table[i].bone - 1u;
		chn.path = static_cast<animation_path_t>(chan_table[i].path);
		chn.interp = static_cast<animation_interp_t>(chan_table[i].interp);

		memcpy(chn.timestamps.data(), pdata + chan_table[i].timestamp_offset, sizeof(float) * chan_table[i].keyframe_count);

		anim.start_time = std::min(anim.start_time, chn.timestamps[0]);
		anim.end_time = std::max(anim.end_time, chn.timestamps.back());

		auto esize_for_path = [](animation_path_t ap) -> size_t
		{
			switch(ap)
			{
			case ANIM_PATH_TRANSLATION:
			case ANIM_PATH_SCALE:
				return 3zu;
			case ANIM_PATH_ROTATION:
				return 4zu;
			default:
				std::unreachable();
			}
		};

		chn.values.resize(chan_table[i].keyframe_count * esize_for_path(chn.path));
		memcpy(chn.values.data(), pdata + chan_table[i].value_offset, esize_for_path(chn.path) * chan_table[i].keyframe_count * sizeof(float));
	}

	auto rid = resource_manager_import_animation(anim);
	context->animation_cache[phash] = rid;
	vfs_close(file);
	return rid;
}

ResourceID resource_manager_load_skeleton(const vfs_path& path)
{
	auto phash = fnv::hash(path.c_str());
	if(context->skeleton_cache.contains(phash))
		return context->skeleton_cache[phash];

	auto file = vfs_open(path, VFS_ACCESS_READ);
	if(file < 0)
	{
		log::error("resource_manager: loading skeleton [{}] failed: could not open file", path.string());
		return ResourceID{};
	}

	const auto* pdata = vfs_map(file);
	const auto* header = reinterpret_cast<const SkeletonFileFormat::Header*>(pdata);

	if(header->magic != SkeletonFileFormat::fmt_magic || header->vmajor != SkeletonFileFormat::fmt_major)
	{
		log::error("resource_manager: loading skeleton [{}] failed: invalid file", path.string());
		vfs_close(file);
		return ResourceID{};
	}

	skeleton_resource skel;
	skel.name = path.filename().string();
	skel.bone_count = static_cast<u16>(header->bone_count);
	skel.bone_names.resize(header->bone_count);
	skel.bone_transforms.resize(header->bone_count);
	skel.bone_parents.resize(header->bone_count);
	skel.bone_inv_bind_matrices.resize(header->bone_count);

	const auto* string_table = reinterpret_cast<const char*>(pdata + header->name_table_offset);
	const auto* transform_table = reinterpret_cast<const Transform*>(pdata + header->transform_table_offset);
	const auto* parent_table = reinterpret_cast<const u32*>(pdata + header->parent_table_offset);
	const auto* matrix_table = reinterpret_cast<const mat4*>(pdata + header->matrix_table_offset);

	for(u32 i = 0; i < header->bone_count; i++)
	{
		skel.bone_names[i] = std::string(string_table);
		string_table += skel.bone_names[i].length() + 1;

		skel.bone_transforms[i] = transform_table[i];
		skel.bone_parents[i] = static_cast<u16>(parent_table[i]);
		skel.bone_inv_bind_matrices[i] = matrix_table[i];
	}

	auto rid = resource_manager_import_skeleton(skel);
	context->skeleton_cache[phash] = rid;
	vfs_close(file);
	return rid;
}
*/
}

