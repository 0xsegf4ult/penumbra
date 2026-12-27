#pragma once

#include <penumbra/types.hpp>

#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

namespace penumbra::asset_baker
{

u64 hash_bytes(std::span<const u8> bytes);
u64 hash_content(std::string_view tag, std::span<const u8> bytes);
std::string sanitize_name(std::string_view name, std::string_view fallback);
std::string relative_ref(std::string_view from_dir, std::string_view target);

struct stored_asset
{
	std::string rel_path;
};

class asset_store
{
public:
	explicit asset_store(std::filesystem::path root);

	stored_asset store(std::string_view category, std::string_view base_name, std::span<const u8> bytes);
	u32 count_for(std::string_view category) const;

	bool failed() const { return failed_; }

private:
	struct category_stats
	{
		u32 written{0};
	};

	std::filesystem::path root_;
	std::unordered_map<std::string, u64> written_;
	std::unordered_map<std::string, category_stats> stats_;
	bool failed_{false};
};

}
