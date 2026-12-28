#include <penumbra/vfs.hpp>
#include <penumbra/panic.hpp>
#include <penumbra/log.h>
#include <penumbra/base.h>
#include <penumbra/hash.hpp>

#include <bit>
#include <expected>
#include <filesystem>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>
#include <string>
#include <string_view>

#if defined __linux__
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>
#elif defined _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace penumbra
{

struct file_t
{
	#if defined __linux__
	int fd;
	#elif defined _WIN32
	HANDLE fd;
	HANDLE map;
	#endif
	size_t size;
	const u8* mapped;
};

struct package_entry
{
	u64 id;
	u64 offset;
	u64 size;
	u32 flags;
	u32 padding;
};

struct package_header
{
	u32 magic; // 0x50474B50 -> PKGP
	u32 version;
	u64 entry_count;
	u64 index_offset;
};

struct mount_t
{
	vfs_slice backing;
	const package_entry* index;
	u64 entry_count;
	u32 version;
	std::unordered_map<u64, const package_entry*> lookup;
};

struct vfs_context_t
{
	std::vector<file_t> table;
	std::vector<u64> bitmap;
	std::unordered_map<std::string, mount_t> mounts;
	std::shared_mutex lock;
};

static vfs_context_t* context = nullptr;

static std::string_view path_generic_view(const vfs_path& path, std::string& storage)
{
#if defined(_WIN32)
	storage = path.generic_string();
	return storage;
#else
	return std::string_view{path.native()};
#endif
}

void vfs_mount(const vfs_path& physical_path)
{
	vfs_slice pkg = vfs_open(physical_path);
	if(!pkg.data)
	{
		log_error("vfs: failed to open [%s]", physical_path.string().c_str());
		return;
	}

	const auto* header = reinterpret_cast<const package_header*>(pkg.data);
	if(header->magic != 0x50474B50 || (header->version != 1 && header->version != 2))
	{
		log_error("vfs: invalid header in package [%s]", physical_path.string().c_str());
		vfs_close(pkg);
		return;
	}

	if(header->index_offset > pkg.size || header->entry_count > (pkg.size - header->index_offset) / sizeof(package_entry))
	{
		log_error("vfs: invalid package index in [%s]", physical_path.string().c_str());
		vfs_close(pkg);
		return;
	}

	mount_t mount
	{
		.backing = pkg,
		.index = reinterpret_cast<const package_entry*>(pkg.data + header->index_offset),
		.entry_count = header->entry_count,
		.version = header->version
	};

	mount.lookup.reserve(static_cast<size_t>(header->entry_count));
	for(u64 i = 0; i < header->entry_count; i++)
		mount.lookup.emplace(mount.index[i].id, &mount.index[i]);

	context->mounts.insert_or_assign(physical_path.stem().string(), std::move(mount));

	log_info("vfs: mounted %s", physical_path.string().c_str());
}

void vfs_init()
{
	context = new vfs_context_t();

	context->table.resize(65536);
	context->bitmap.resize(65536 / 64);

	for(size_t i = 0; i < context->bitmap.size(); i++)
		context->bitmap[i] = ~(0ull);
}

void vfs_shutdown()
{
	for(auto& [path, pkg] : context->mounts)
		vfs_close(pkg.backing);

	delete context;
}

static s32 get_free_fd()
{
	std::unique_lock<std::shared_mutex> r_lock{context->lock};

	for(size_t i = 0; i < context->bitmap.size(); i++)
	{
		u64 cur_word = context->bitmap[i];
		if(cur_word == 0)
			continue;

		int index = __builtin_ctzll(cur_word);
		context->bitmap[i] &= ~(1ull << index);
		return (i * 64 + index);
	}

	log_error("vfs: out of file descriptors");
	return -1;
}

static void release_fd(s32 fd)
{
	std::unique_lock<std::shared_mutex> w_lock{context->lock};

	auto bmp_offset = fd / 64;
	auto bit_offset = fd % 64;
	context->bitmap[bmp_offset] |= (1ull << bit_offset);
}

vfs_slice vfs_open(const vfs_path& p)
{
	std::string path_storage;
	const std::string_view path_string = path_generic_view(p, path_storage);
	const size_t scheme_end = path_string.find("://");
	if(scheme_end != std::string_view::npos)
	{
		const std::string_view mount_name = path_string.substr(0, scheme_end);
		for(auto& [name, mount] : context->mounts)
		{
			if(std::string_view{name} != mount_name)
				continue;

			const std::string_view relative = path_string.substr(scheme_end + 3);
			const u64 id = (mount.version >= 2) ? fnv1a_hash(relative) : fnv1a_hash(path_string);
			if(auto it = mount.lookup.find(id); it != mount.lookup.end())
				return {mount.backing.data + it->second->offset, it->second->size, 0};
			return {};
		}
	}

	const u64 id = fnv1a_hash(path_string);
	for(auto& [prefix, mount] : context->mounts)
	{
		// Legacy path-prefix matching (without an explicit scheme separator).
		if(!path_string.starts_with(prefix))
			continue;

		if(auto it = mount.lookup.find(id); it != mount.lookup.end())
			return {mount.backing.data + it->second->offset, it->second->size, 0};
	}

	s32 handle = get_free_fd();
	if(handle < 0)
		return {};

	file_t& f = context->table[handle];
	f.size = 0;
	f.mapped = nullptr;
	#if defined _WIN32
	f.map = 0;
	#endif

	auto fail = [&]() -> vfs_slice
	{
		release_fd(handle);
		return {};
	};

	if(!std::filesystem::exists(p))
		return fail();

	if(std::filesystem::is_directory(p))
		return fail();

	#if defined __linux__

	f.fd = open(p.c_str(), O_RDONLY);
	if(f.fd < 0)
	{
		std::perror("vfs_open: open() failed");
		return fail();
	}

	struct stat file_info;
	if(fstat(f.fd, &file_info) < 0)
	{
		std::perror("vfs_open: stat() failed");
		close(f.fd);
		return fail();
	}
	f.size = static_cast<size_t>(file_info.st_size);

	if(f.size > 0)
	{
		f.mapped = reinterpret_cast<const u8*>(mmap(nullptr, f.size, PROT_READ, MAP_PRIVATE, f.fd, 0));
		if(f.mapped == MAP_FAILED)
		{
			std::perror("vfs_open: mmap() failed");
			f.mapped = nullptr;
			close(f.fd);
			return fail();
		}
	}
	#elif defined _WIN32

	f.fd = CreateFileW
	(
		p.c_str(),
		GENERIC_READ,
		0,
		nullptr,
		OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL,
		0
	);

	if(f.fd == INVALID_HANDLE_VALUE)
	{
		log_error("vfs_open: CreateFileW failed: %s", GetLastError());
		return fail();
	}

	LARGE_INTEGER fsize;
	if(!GetFileSizeEx(f.fd, &fsize))
	{
		log_error("vfs_open: GetFileSizeEx failed: %s", GetLastError());
		CloseHandle(f.fd);
		return fail();
	}

	f.size = static_cast<size_t>(fsize.QuadPart);

	if(f.size > 0)
	{
		f.map = CreateFileMapping
		(
			f.fd,
			nullptr,
			PAGE_READONLY,
			0,
			0,
			nullptr
		);

		if(f.map == 0)
		{
			log_error("vfs_open: CreateFileMapping failed: %s", GetLastError());
			CloseHandle(f.fd);
			return fail();
		}

		f.mapped = reinterpret_cast<u8*>(MapViewOfFile
		(
			f.map,
			FILE_MAP_READ,
			0, 0, 0
		));

		if(f.mapped == nullptr)
		{
			log_error("vfs_open: MapViewOfFile failed: %s", GetLastError());
			CloseHandle(f.map);
			CloseHandle(f.fd);
			return fail();
		}
	}
	#else
	static_assert(false, "vfs_open not implemented");
	#endif

	return {f.mapped, f.size, static_cast<u32>(handle) + 1};
}

void vfs_close(vfs_slice file)
{
	if(!file.vfs_slot)
		return;

	file_t& f = context->table[file.vfs_slot - 1];
	#if defined __linux__
	if(f.mapped)
		munmap((void*)f.mapped, f.size);
	close(f.fd);
	#elif defined _WIN32
	if(f.mapped)
		UnmapViewOfFile(f.mapped);
	if(f.map)
		CloseHandle(f.map);
	CloseHandle(f.fd);
	#else
	static_assert(false, "vfs_close not implemented");
	#endif

	release_fd(file.vfs_slot - 1);
}

vfs_slice vfs_open_by_id(u64 id)
{
	for(auto& [prefix, mount] : context->mounts)
	{
		if(auto it = mount.lookup.find(id); it != mount.lookup.end())
			return {mount.backing.data + it->second->offset, it->second->size, 0};
	}

	return {};
}

vfs_path vfs_resolve_relative(const vfs_path& source, std::string_view reference)
{
	if(reference.empty())
		return {};

	if(reference.find("://") != std::string_view::npos)
		return vfs_path{std::string(reference)};

	std::string source_storage;
	const std::string_view source_string = path_generic_view(source, source_storage);
	std::string_view prefix;
	std::string_view relative_source = source_string;

	if(const size_t scheme = relative_source.find("://"); scheme != std::string_view::npos)
	{
		prefix = relative_source.substr(0, scheme + 3);
		relative_source = relative_source.substr(scheme + 3);
	}
	else if(!relative_source.empty() && relative_source.front() == '/')
	{
		prefix = "/";
	}

	std::string_view base;
	if(const size_t slash = relative_source.rfind('/'); slash != std::string_view::npos)
		base = relative_source.substr(0, slash + 1);

	const size_t prefix_len = prefix.size();
	size_t component_count = 0;
	std::string normalized;
	normalized.reserve(prefix_len + base.size() + reference.size() + 1u);
	normalized.append(prefix);

	auto append_part = [&](std::string_view part) -> bool
	{
		if(part.empty() || part == ".")
			return true;

		if(part == "..")
		{
			if(component_count == 0)
				return false;

			if(component_count == 1)
			{
				normalized.resize(prefix_len);
			}
			else
			{
				const size_t slash = normalized.rfind('/');
				if(slash == std::string::npos || slash < prefix_len)
					return false;
				normalized.resize(slash);
			}

			component_count--;
			return true;
		}

		if(component_count > 0)
			normalized.push_back('/');
		normalized.append(part.data(), part.size());
		component_count++;
		return true;
	};

	auto process_parts = [&](std::string_view text) -> bool
	{
		size_t cursor = 0;
		while(cursor <= text.size())
		{
			const size_t slash = text.find('/', cursor);
			const size_t end = (slash == std::string_view::npos) ? text.size() : slash;
			if(!append_part(text.substr(cursor, end - cursor)))
				return false;
			if(slash == std::string_view::npos)
				break;
			cursor = slash + 1;
		}
		return true;
	};

	if(!process_parts(base) || !process_parts(reference))
		return {};

	if(component_count == 0)
		return {};

	return vfs_path{std::move(normalized)};
}

}
