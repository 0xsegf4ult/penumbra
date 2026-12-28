#include <penumbra/asset_baker/asset_store.hpp>

#include <cctype>
#include <cstdint>
#include <format>
#include <fstream>
#include <iostream>
#include <utility>
#include <vector>

namespace penumbra::asset_baker
{

namespace
{

constexpr u64 fnv_basis = 0xcbf29ce484222325ULL;
constexpr u64 fnv_prime = 0x100000001b3ULL;

u64 fnv_append(u64 hash, const u8* data, size_t size)
{
	for(size_t i = 0; i < size; i++)
	{
		hash ^= static_cast<u64>(data[i]);
		hash *= fnv_prime;
	}
	return hash;
}

}

u64 hash_bytes(std::span<const u8> bytes)
{
	return fnv_append(fnv_basis, bytes.data(), bytes.size());
}

u64 hash_content(std::string_view tag, std::span<const u8> bytes)
{
	u64 hash = hash_bytes(std::span{reinterpret_cast<const u8*>(tag.data()), tag.size()});
	return fnv_append(hash, bytes.data(), bytes.size());
}

std::string sanitize_name(std::string_view name, std::string_view fallback)
{
	std::string out;
	out.reserve(name.size());

	for(unsigned char ch : name)
	{
		if(std::isalnum(ch) || ch == '_' || ch == '-')
			out.push_back(static_cast<char>(ch));
		else if(!out.empty() && out.back() != '_')
			out.push_back('_');
	}

	while(!out.empty() && out.front() == '_')
		out.erase(out.begin());
	while(!out.empty() && out.back() == '_')
		out.pop_back();

	if(out.empty())
		out = std::string{fallback};

	if(out.size() > 48)
		out.resize(48);
	while(!out.empty() && out.back() == '_')
		out.pop_back();

	if(out.empty())
		out = "asset";

	return out;
}

std::string relative_ref(std::string_view from_dir, std::string_view target)
{
	if(from_dir.empty())
		return std::string{target};

	const std::string prefix = std::format("{}/", from_dir);
	if(target.starts_with(prefix))
		return std::string{target.substr(prefix.size())};

	return std::format("../{}", target);
}

asset_store::asset_store(std::filesystem::path root)
	: root_(std::move(root))
{
	constexpr const char* categories[] = {"geometry", "materials", "textures", "collision"};
	for(const char* category : categories)
	{
		std::error_code ec;
		std::filesystem::create_directories(root_ / category, ec);
		if(ec)
		{
			std::cerr << "asset_baker: failed to create directory " << (root_ / category).string()
			          << ": " << ec.message() << "\n";
			failed_ = true;
		}
	}
}

stored_asset asset_store::store(std::string_view category, std::string_view base_name, std::span<const u8> bytes)
{
	const u64 content_hash = hash_content(category, bytes);
	const std::string base = sanitize_name(base_name, "asset");
	const std::string candidate = std::format("{}/{}", category, base);

	std::string rel_path;
	for(u32 attempt = 0; attempt < 1024; attempt++)
	{
		rel_path = attempt == 0 ? candidate : std::format("{}_{}", candidate, attempt + 1u);

		if(auto it = written_.find(rel_path); it != written_.end())
		{
			if(it->second == content_hash)
				return stored_asset{rel_path};
			continue;
		}

		break;
	}

	if(rel_path.empty() || written_.contains(rel_path))
	{
		std::cerr << "asset_baker: failed to allocate a unique path for asset " << candidate << "\n";
		failed_ = true;
		return {};
	}

	const std::filesystem::path full_path = root_ / rel_path;

	std::ofstream out(full_path, std::ios::binary | std::ios::trunc);
	if(!out)
	{
		std::cerr << "asset_baker: failed to open " << full_path.string() << " for writing\n";
		failed_ = true;
		return {};
	}

	if(!bytes.empty())
		out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	if(!out)
	{
		std::cerr << "asset_baker: failed to write " << full_path.string() << "\n";
		failed_ = true;
		return {};
	}

	written_[rel_path] = content_hash;
	stats_[std::string{category}].written++;
	return stored_asset{rel_path};
}

u32 asset_store::count_for(std::string_view category) const
{
	auto it = stats_.find(std::string{category});
	return it == stats_.end() ? 0u : it->second.written;
}

}
