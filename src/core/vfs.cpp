#include <penumbra/vfs.h>
#include <penumbra/log.h>
#include <penumbra/base.h>
#include <penumbra/hash.h>

#include <errno.h>
#include <string.h>

#if defined __linux__
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <unistd.h>
#elif defined _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace penumbra {

struct file_t {
	#if defined __linux__
	int fd;
	#elif defined _WIN32
	HANDLE fd;
	HANDLE map;
	#endif
	usize size;
	const u8* mapped;
};

struct package_entry {
	u64 id;
	u64 offset;
	u64 size;
	u32 flags;
	u32 padding;
};

struct package_header {
	u32 magic; // 0x50474B50 -> PKGP
	u32 version;
	u64 entry_count;
	u64 index_offset;
};

struct mount_entry {
	u64 id;
	const package_entry* entry;
};

struct mount_t {
	String name;
	vfs_slice backing;
	const package_entry* index;
	u64 entry_count;
	u32 version;
	Array<mount_entry> entries;
};

struct vfs_context_t {
	Arena* arena;
	Array<file_t> table;
	Array<u64> bitmap;
	Array<mount_t> mounts;
};

static vfs_context_t* context = nullptr;

String vfs_path_stem(Arena* arena, String path)
{
	usize start = 0;
	for(usize i = 0; i < path.len; i++) {
		if(path.data[i] == '/' || path.data[i] == '\\')
			start = i + 1;
	}

	usize end = path.len;
	for(usize i = path.len; i > start; i--) {
		if(i >= start + 2 && path.data[i - 1] == '.') {
			end = i - 1;
			break;
		}
	}

	return str_push_copy(arena, String{path.data + start, end - start});
}

static const package_entry* mount_lookup(const mount_t& mount, u64 id)
{
	for(usize i = 0; i < mount.entries.len; i++) {
		if(mount.entries[i].id == id)
			return mount.entries[i].entry;
	}

	return nullptr;
}

void vfs_mount(String physical_path)
{
	vfs_slice pkg = vfs_open(physical_path);
	if(!pkg.data) {
		log_error("vfs: failed to open [" STR_PRI "]", STR_FMT(physical_path));
		return;
	}

	const auto* header = reinterpret_cast<const package_header*>(pkg.data);
	if(header->magic != 0x50474B50 || (header->version != 1 && header->version != 2)) {
		log_error("vfs: invalid header in package [" STR_PRI "]", STR_FMT(physical_path));
		vfs_close(pkg);
		return;
	}

	if(header->index_offset > pkg.size || header->entry_count > (pkg.size - header->index_offset) / sizeof(package_entry)) {
		log_error("vfs: invalid package index in [" STR_PRI "]", STR_FMT(physical_path));
		vfs_close(pkg);
		return;
	}

	mount_t mount{};
	mount.name = vfs_path_stem(context->arena, physical_path);
	mount.backing = pkg;
	mount.index = reinterpret_cast<const package_entry*>(pkg.data + header->index_offset);
	mount.entry_count = header->entry_count;
	mount.version = header->version;
	mount.entries = array_init<mount_entry>(context->arena, static_cast<usize>(header->entry_count));

	for(u64 i = 0; i < header->entry_count; i++)
		array_push(&mount.entries, mount_entry{mount.index[i].id, &mount.index[i]});

	usize existing = STR_NPOS;
	for(usize i = 0; i < context->mounts.len; i++) {
		if(context->mounts[i].name == mount.name) {
			existing = i;
			break;
		}
	}

	if(existing != STR_NPOS)
		context->mounts[existing] = mount;
	else
		array_push(&context->mounts, mount);

	log_info("vfs: mounted " STR_PRI, STR_FMT(physical_path));
}

void vfs_init(Arena* arena)
{
	context = arena_push<vfs_context_t>(arena);
	context->arena = arena;
	context->table = array_init<file_t>(context->arena, 65536);
	context->table.len = 65536;
	context->bitmap = array_init<u64>(context->arena, 65536 / 64);
	context->bitmap.len = 65536 / 64;
	context->mounts = array_init<mount_t>(context->arena, 8);

	for(usize i = 0; i < context->bitmap.len; i++)
		context->bitmap[i] = ~(0ull);
}

void vfs_shutdown()
{
	for(usize i = 0; i < context->mounts.len; i++)
		vfs_close(context->mounts[i].backing);
}

static s32 get_free_fd()
{
	for(usize i = 0; i < context->bitmap.len; i++) {
		u64 cur_word = context->bitmap[i];
		if(cur_word == 0)
			continue;

		int index = __builtin_ctzll(cur_word);
		context->bitmap[i] &= ~(1ull << index);
		return static_cast<s32>(i * 64 + index);
	}

	log_error("vfs: out of file descriptors");
	return -1;
}

static void release_fd(s32 fd)
{
	auto bmp_offset = fd / 64;
	auto bit_offset = fd % 64;
	context->bitmap[bmp_offset] |= (1ull << bit_offset);
}

static vfs_slice vfs_open_physical(String path_string)
{
	if(path_string.len == 0)
		return {};

	auto scratch = scratch_get();
	auto c_path = (const char*)str_push_copy(scratch.arena, path_string).data;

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
		scratch_end(scratch);
		return {};
	};

	#if defined __linux__
	struct stat path_info;
	if(stat(c_path, &path_info) < 0)
		return fail();
	if(S_ISDIR(path_info.st_mode))
		return fail();

	f.fd = open(c_path, O_RDONLY);
	if(f.fd < 0) {
		log_error("vfs_open: open() failed: %s", strerror(errno));
		return fail();
	}

	struct stat file_info;
	if(fstat(f.fd, &file_info) < 0) {
		log_error("vfs_open: stat() failed: %s", strerror(errno));
		close(f.fd);
		return fail();
	}
	f.size = static_cast<usize>(file_info.st_size);

	if(f.size > 0) {
		f.mapped = reinterpret_cast<const u8*>(mmap(nullptr, f.size, PROT_READ, MAP_PRIVATE, f.fd, 0));
		if(f.mapped == MAP_FAILED) {
			log_error("vfs_open: mmap() failed: %s", strerror(errno));
			f.mapped = nullptr;
			close(f.fd);
			return fail();
		}
	}
	#elif defined _WIN32
	struct _stat64 path_info;
	if(_stat64(c_path, &path_info) != 0 || (path_info.st_mode & _S_IFDIR))
		return fail();

	f.fd = CreateFileA(
		c_path,
		GENERIC_READ,
		0,
		nullptr,
		OPEN_EXISTING,
		FILE_ATTRIBUTE_NORMAL,
		0
	);

	if(f.fd == INVALID_HANDLE_VALUE) {
		log_error("vfs_open: CreateFileA failed: %lu", GetLastError());
		return fail();
	}

	LARGE_INTEGER fsize;
	if(!GetFileSizeEx(f.fd, &fsize)) {
		log_error("vfs_open: GetFileSizeEx failed: %lu", GetLastError());
		CloseHandle(f.fd);
		return fail();
	}

	f.size = static_cast<usize>(fsize.QuadPart);

	if(f.size > 0) {
		f.map = CreateFileMapping(
			f.fd,
			nullptr,
			PAGE_READONLY,
			0,
			0,
			nullptr
		);

		if(f.map == 0) {
			log_error("vfs_open: CreateFileMapping failed: %lu", GetLastError());
			CloseHandle(f.fd);
			return fail();
		}

		f.mapped = reinterpret_cast<u8*>(MapViewOfFile(
			f.map,
			FILE_MAP_READ,
			0, 0, 0
		));

		if(f.mapped == nullptr) {
			log_error("vfs_open: MapViewOfFile failed: %lu", GetLastError());
			CloseHandle(f.map);
			CloseHandle(f.fd);
			return fail();
		}
	}
	#else
	static_assert(false, "vfs_open not implemented");
	#endif

	scratch_end(scratch);

	return {f.mapped, f.size, static_cast<u32>(handle) + 1};
}

vfs_slice vfs_open(String path_string)
{
	const usize scheme_end = str_find(path_string, "://", 0);
	if(scheme_end != STR_NPOS) {
		const String mount_name{path_string.data, scheme_end};
		for(usize i = 0; i < context->mounts.len; i++) {
			auto& mount = context->mounts[i];
			if(mount.name != mount_name)
				continue;

			const String relative{path_string.data + scheme_end + 3, path_string.len - scheme_end - 3};
			const u64 id = (mount.version >= 2) ? fnv1a_hash(relative) : fnv1a_hash(path_string);
			if(const package_entry* entry = mount_lookup(mount, id))
				return {mount.backing.data + entry->offset, entry->size, 0};
			return {};
		}
	}

	const u64 id = fnv1a_hash(path_string);
	for(usize i = 0; i < context->mounts.len; i++) {
		auto& mount = context->mounts[i];
		// Legacy path-prefix matching (without an explicit scheme separator).
		if(!str_starts_with(path_string, mount.name))
			continue;

		if(const package_entry* entry = mount_lookup(mount, id))
			return {mount.backing.data + entry->offset, entry->size, 0};
	}

	return vfs_open_physical(path_string);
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
	for(usize i = 0; i < context->mounts.len; i++) {
		const auto& mount = context->mounts[i];
		if(const package_entry* entry = mount_lookup(mount, id))
			return {mount.backing.data + entry->offset, entry->size, 0};
	}

	return {};
}

String vfs_resolve_relative(Arena* arena, String source, String reference)
{
	if(reference.len == 0)
		return {};

	if(str_find(reference, "://", 0) != STR_NPOS)
		return str_push_copy(arena, reference);

	const String source_string = source;
	String prefix{};
	String relative_source = source_string;

	if(const usize scheme = str_find(relative_source, "://", 0); scheme != STR_NPOS) {
		prefix = {relative_source.data, scheme + 3};
		relative_source = {relative_source.data + scheme + 3, relative_source.len - scheme - 3};
	}
	else if(relative_source.len > 0 && relative_source.data[0] == '/') {
		prefix = "/";
	}

	String base{};
	if(const usize slash = str_rfind_char(relative_source, '/'); slash != STR_NPOS)
		base = {relative_source.data, slash + 1};

	Array<char> out = array_init<char>(arena, source.len + reference.len + 1);

	auto append_raw = [&](String part)
	{
		if(part.len == 0)
			return;
		char* dst = array_push_uninit(&out, part.len);
		memcpy(dst, part.data, part.len);
	};

	append_raw(prefix);
	const usize prefix_len = out.len;
	usize component_count = 0;

	auto append_part = [&](String part) -> bool
	{
		if(part.len == 0 || (part.len == 1 && part.data[0] == '.'))
			return true;

		if(part.len == 2 && part.data[0] == '.' && part.data[1] == '.') {
			if(component_count == 0)
				return false;

			if(component_count == 1) {
				out.len = prefix_len;
			} else {
				usize slash = STR_NPOS;
				for(usize i = out.len; i > 0; i--) {
					if(out.data[i - 1] == '/') {
						slash = i - 1;
						break;
					}
				}
				if(slash == STR_NPOS || slash < prefix_len)
					return false;
				out.len = slash;
			}

			component_count--;
			return true;
		}

		if(component_count > 0)
			append_raw("/");
		append_raw(part);
		component_count++;
		return true;
	};

	auto process_parts = [&](String text) -> bool
	{
		usize cursor = 0;
		while(cursor <= text.len) {
			const usize slash = str_find(text, "/", cursor);
			const usize end = (slash == STR_NPOS) ? text.len : slash;
			if(!append_part(String{text.data + cursor, end - cursor}))
				return false;
			if(slash == STR_NPOS)
				break;
			cursor = slash + 1;
		}
		return true;
	};

	if(!process_parts(base) || !process_parts(reference))
		return {};

	if(component_count == 0)
		return {};

	return {out.data, out.len};
}

}
