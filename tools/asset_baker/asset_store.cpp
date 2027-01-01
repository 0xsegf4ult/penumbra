#include <penumbra/asset_baker/asset_store.hpp>

#include <penumbra/file.h>

#include <ctype.h>
#include <stdio.h>

namespace penumbra::asset_baker
{

namespace
{

constexpr u64 fnv_basis = 0xcbf29ce484222325ULL;
constexpr u64 fnv_prime = 0x100000001b3ULL;

u64 fnv_append(u64 hash, const u8* data, usize size)
{
	for(usize i = 0; i < size; i++)
	{
		hash ^= static_cast<u64>(data[i]);
		hash *= fnv_prime;
	}
	return hash;
}

}

u64 hash_bytes(Slice<const u8> bytes)
{
	return fnv_append(fnv_basis, bytes.data, bytes.len);
}

u64 hash_content(String tag, Slice<const u8> bytes)
{
	u64 hash = fnv_append(fnv_basis, reinterpret_cast<const u8*>(tag.data), tag.len);
	return fnv_append(hash, bytes.data, bytes.len);
}

String sanitize_name(Arena* arena, String name, String fallback)
{
	StringBuilder out = str_builder_init(arena, name.len + 1);

	for(usize i = 0; i < name.len; i++)
	{
		const unsigned char ch = static_cast<unsigned char>(name.data[i]);
		const bool valid = isalnum(ch) || ch == '_' || ch == '-';
		if(valid)
		{
			array_push(&out.data, static_cast<char>(ch));
		}
		else if(out.data.len > 0 && out.data[out.data.len - 1] != '_')
		{
			array_push(&out.data, '_');
		}
	}

	usize start = 0;
	while(start < out.data.len && out.data[start] == '_')
		start++;
	if(start > 0)
	{
		for(usize i = start; i < out.data.len; i++)
			out.data[i - start] = out.data[i];
		out.data.len -= start;
	}

	while(out.data.len > 0 && out.data[out.data.len - 1] == '_')
		out.data.len--;

	if(out.data.len == 0)
	{
		for(usize i = 0; i < fallback.len; i++)
			array_push(&out.data, fallback.data[i]);
	}

	if(out.data.len > 48)
		out.data.len = 48;

	while(out.data.len > 0 && out.data[out.data.len - 1] == '_')
		out.data.len--;

	if(out.data.len == 0)
	{
		for(usize i = 0; i < 5; i++)
			array_push(&out.data, "asset"[i]);
	}

	return str_builder_commit(&out, false);
}

String relative_ref(Arena* arena, String from_dir, String target)
{
	if(from_dir.len == 0)
		return target;

	if(target.len >= from_dir.len + 1 &&
		memcmp(target.data, from_dir.data, from_dir.len) == 0 &&
		target.data[from_dir.len] == '/')
	{
		return {target.data + from_dir.len + 1, target.len - from_dir.len - 1};
	}

	return str_pushf(arena, "../" STR_PRI, STR_FMT(target));
}

void asset_store_init(asset_store* store, Arena* arena, String root)
{
	*store = {};
	store->arena = arena;
	store->root = root;
	store->written = array_init<asset_store_entry>(arena, 64);
	store->stats = array_init<asset_store_stats>(arena, 8);

	const char* categories[] = {"geometry", "materials", "textures", "collision"};
	for(usize i = 0; i < sizeof(categories) / sizeof(categories[0]); i++)
	{
		const String category = str_from_cstr(categories[i]);
		const String path = str_pushf(arena, STR_PRI "/" STR_PRI, STR_FMT(root), STR_FMT(category));
		if(!directory_create_recursive(path))
		{
			fprintf(stderr, "asset_baker: failed to create directory " STR_PRI "\n", STR_FMT(path));
			store->failed = true;
		}
	}
}

stored_asset asset_store_store(asset_store* store, String category, String base_name, Slice<const u8> bytes)
{
	Arena* arena = store->arena;
	const u64 content_hash = hash_content(category, bytes);
	const String base = sanitize_name(arena, base_name, "asset");
	const String candidate = str_pushf(arena, STR_PRI "/" STR_PRI, STR_FMT(category), STR_FMT(base));

	String rel_path{};
	for(u32 attempt = 0; attempt < 1024; attempt++)
	{
		rel_path = attempt == 0
			? candidate
			: str_pushf(arena, STR_PRI "_%u", STR_FMT(candidate), attempt + 1u);

		bool duplicate = false;
		for(usize i = 0; i < store->written.len; i++)
		{
			if(store->written[i].rel_path == rel_path)
			{
				if(store->written[i].hash == content_hash)
					return stored_asset{rel_path};
				duplicate = true;
				break;
			}
		}

		if(!duplicate)
			break;

		rel_path = {};
	}

	if(rel_path.len == 0)
	{
		fprintf(stderr, "asset_baker: failed to allocate a unique path for asset " STR_PRI "\n", STR_FMT(candidate));
		store->failed = true;
		return {};
	}

	const String full_path = str_pushf(arena, STR_PRI "/" STR_PRI, STR_FMT(store->root), STR_FMT(rel_path));
	String write_error{};
	if(!file_write_all(full_path, bytes, &write_error))
	{
		fprintf(stderr, "asset_baker: failed to write " STR_PRI ": " STR_PRI "\n", STR_FMT(full_path), STR_FMT(write_error));
		store->failed = true;
		return {};
	}

	array_push(&store->written, asset_store_entry{rel_path, content_hash});

	bool found = false;
	for(usize i = 0; i < store->stats.len; i++)
	{
		if(store->stats[i].category == category)
		{
			store->stats[i].written++;
			found = true;
			break;
		}
	}
	if(!found)
		array_push(&store->stats, asset_store_stats{category, 1});

	return stored_asset{rel_path};
}

u32 asset_store_count_for(const asset_store* store, String category)
{
	for(usize i = 0; i < store->stats.len; i++)
	{
		if(store->stats[i].category == category)
			return store->stats[i].written;
	}
	return 0u;
}

}
