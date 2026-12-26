#include <penumbra/vfs.hpp>
#include <penumbra/panic.hpp>
#include <penumbra/log.hpp>
#include <penumbra/types.hpp>
#include <penumbra/hash.hpp>

#include <bit>
#include <expected>
#include <filesystem>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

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
};

struct vfs_context_t
{
	std::vector<file_t> table;
	std::vector<u64> bitmap;
	std::unordered_map<std::string, mount_t> mounts;
	std::shared_mutex lock;
};

static vfs_context_t* context = nullptr;

void vfs_mount(const vfs_path& physical_path)
{
	vfs_slice pkg = vfs_open(physical_path);
	if(!pkg.data)
	{
		log::error("vfs: failed to open [{}]", physical_path.string());
		return;
	}

	const auto* header = reinterpret_cast<const package_header*>(pkg.data);
	if(header->magic != 0x50474B50)
	{
		log::error("vfs: invalid magic in [{}]", physical_path.string());
		vfs_close(pkg);
		return;
	}

	context->mounts[physical_path.stem().string()] = {
		.backing = pkg,
		.index = reinterpret_cast<const package_entry*>(pkg.data + header->index_offset),
		.entry_count = header->entry_count
	};

	log::info("vfs: mounted {}", physical_path.string());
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

	log::error("vfs: out of file descriptors");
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
	u64 id = fnv1a_hash(p.string());
	for(auto& [prefix, mount] : context->mounts) 
    	{
        	if(p.string().starts_with(prefix)) 
		{
			for(u64 i = 0; i < mount.entry_count; ++i) 
			{
			    if(mount.index[i].id == id) 
            			return {mount.backing.data + mount.index[i].offset, mount.index[i].size, 0};
			}
       		}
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
		log::error("vfs_open: CreateFileW failed: {}", GetLastError());
		return fail();
	}

	LARGE_INTEGER fsize;
	if(!GetFileSizeEx(f.fd, &fsize))
	{
		log::error("vfs_open: GetFileSizeEx failed: {}", GetLastError());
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
			log::error("vfs_open: CreateFileMapping failed: {}", GetLastError());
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
			log::error("vfs_open: MapViewOfFile failed: {}", GetLastError());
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
        for(u64 i = 0; i < mount.entry_count; ++i) 
	{
            if(mount.index[i].id == id) 
	    {
                return {mount.backing.data + mount.index[i].offset, mount.index[i].size, 0};
            }
        }
    }

    return {};
}

}
