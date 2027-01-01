#pragma once

#include <penumbra/base.h>

namespace penumbra::asset_baker
{

u64 hash_bytes(Slice<const u8> bytes);
u64 hash_content(String tag, Slice<const u8> bytes);
String sanitize_name(Arena* arena, String name, String fallback);
String relative_ref(Arena* arena, String from_dir, String target);

struct stored_asset
{
	String rel_path;
};

struct asset_store_entry
{
	String rel_path;
	u64 hash;
};

struct asset_store_stats
{
	String category;
	u32 written;
};

struct asset_store
{
	Arena* arena;
	String root;
	Array<asset_store_entry> written;
	Array<asset_store_stats> stats;
	bool failed;
};

void asset_store_init(asset_store* store, Arena* arena, String root);
stored_asset asset_store_store(asset_store* store, String category, String base_name, Slice<const u8> bytes);
u32 asset_store_count_for(const asset_store* store, String category);
inline bool asset_store_failed(const asset_store* store) { return store->failed; }

}
