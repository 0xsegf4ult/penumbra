#include <penumbra/base.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#include <sys/stat.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

bool penumbra_assert_fail(const char*, const char*, int)
{
	return false;
}

namespace penumbra
{

void* heap_allocate(usize size, String)
{
	return calloc(1, size);
}

void heap_free(void* ptr)
{
	free(ptr);
}

void arena_register(Arena*, String, Arena*)
{
}

void arena_unregister(Arena*)
{
}

}

using namespace penumbra;

// FNV-1a 64-bit hash
constexpr u64 fnv1a_hash(String str)
{
	u64 hash = 0xcbf29ce484222325ULL;
	for(usize i = 0; i < str.len; i++)
	{
		hash ^= static_cast<u64>(static_cast<u8>(str.data[i]));
		hash *= 0x100000001b3ULL;
	}
	return hash;
}

struct AssetEntry
{
	u64 id;
	u64 offset;
	u64 size;
	u32 flags;
	u32 padding;
};

struct PackageHeader
{
	u32 magic;      // 'PKGP' -> 0x50474B50
	u32 version;
	u64 entry_count;
	u64 index_offset;
};

namespace
{

struct PackedFile
{
	String rel_path;
	const u8* data;
	u64 size;
};

struct walk_pass
{
	const char* root;
	bool collect;
	u64 count;
	u64 path_bytes;
	u64 file_bytes;
	Array<PackedFile>* files;
	u8* data;
	usize data_pos;
	Arena* arena;
	bool failed;
};

char* join_path(char* out, usize out_cap, const char* a, const char* b)
{
	const usize a_len = strlen(a);
	const usize b_len = strlen(b);
	if(a_len + 1 + b_len + 1 > out_cap)
		return nullptr;

	memcpy(out, a, a_len);
	out[a_len] = '/';
	memcpy(out + a_len + 1, b, b_len);
	out[a_len + 1 + b_len] = '\0';
	return out;
}

char* make_full_path(char* out, usize out_cap, const char* root, const char* rel)
{
	if(rel[0] == '\0')
	{
		const usize len = strlen(root);
		if(len + 1 > out_cap)
			return nullptr;
		memcpy(out, root, len + 1);
		return out;
	}
	return join_path(out, out_cap, root, rel);
}

void handle_file(walk_pass& pass, const char* full_path, const char* rel_path, const char* name, u64 size)
{
	usize rel_len = 0;
	char rel_buf[4096];
	if(rel_path[0] != '\0')
	{
		const usize prefix_len = strlen(rel_path);
		const usize name_len = strlen(name);
		if(prefix_len + 1 + name_len >= sizeof(rel_buf))
		{
			fprintf(stderr, "asset_packer: path too long: %s/%s\n", rel_path, name);
			pass.failed = true;
			return;
		}
		memcpy(rel_buf, rel_path, prefix_len);
		rel_buf[prefix_len] = '/';
		memcpy(rel_buf + prefix_len + 1, name, name_len + 1);
		rel_len = prefix_len + 1 + name_len;
	}
	else
	{
		rel_len = strlen(name);
		if(rel_len >= sizeof(rel_buf))
		{
			fprintf(stderr, "asset_packer: path too long: %s\n", name);
			pass.failed = true;
			return;
		}
		memcpy(rel_buf, name, rel_len + 1);
	}

	if(!pass.collect)
	{
		pass.count++;
		pass.path_bytes += rel_len;
		pass.file_bytes += size;
		return;
	}

	char* stored_path = (char*)arena_push_raw(pass.arena, rel_len, 1);
	memcpy(stored_path, rel_buf, rel_len);
	const String rel_string{stored_path, rel_len};

	FILE* file = fopen(full_path, "rb");
	if(!file)
	{
		fprintf(stderr, "asset_packer: failed to open %s\n", full_path);
		pass.failed = true;
		return;
	}

	u8* dst = pass.data + pass.data_pos;
	if(size > 0 && fread(dst, 1, size, file) != size)
	{
		fclose(file);
		fprintf(stderr, "asset_packer: failed to read %s\n", full_path);
		pass.failed = true;
		return;
	}
	fclose(file);

	pass.data_pos += static_cast<usize>(size);
	array_push(pass.files, PackedFile{rel_string, dst, size});
}

void walk_dir(walk_pass& pass, const char* rel_path)
{
	char dir_path[4096];
	if(!make_full_path(dir_path, sizeof(dir_path), pass.root, rel_path))
	{
		fprintf(stderr, "asset_packer: path too long: %s/%s\n", pass.root, rel_path);
		pass.failed = true;
		return;
	}

#if defined(_WIN32)
	char search_pattern[4096];
	join_path(search_pattern, sizeof(search_pattern), dir_path, "*");
	WIN32_FIND_DATAA find_data{};
	HANDLE handle = FindFirstFileA(search_pattern, &find_data);
	if(handle == INVALID_HANDLE_VALUE)
		return;

	do
	{
		const char* name = find_data.cFileName;
		if(strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
			continue;

		char child_rel[4096];
		if(rel_path[0] != '\0')
		{
			const usize prefix_len = strlen(rel_path);
			const usize name_len = strlen(name);
			if(prefix_len + 1 + name_len >= sizeof(child_rel))
			{
				pass.failed = true;
				continue;
			}
			memcpy(child_rel, rel_path, prefix_len);
			child_rel[prefix_len] = '/';
			memcpy(child_rel + prefix_len + 1, name, name_len + 1);
		}
		else
		{
			const usize name_len = strlen(name);
			if(name_len >= sizeof(child_rel))
			{
				pass.failed = true;
				continue;
			}
			memcpy(child_rel, name, name_len + 1);
		}

		char child_full[4096];
		if(!make_full_path(child_full, sizeof(child_full), pass.root, child_rel))
		{
			pass.failed = true;
			continue;
		}

		struct _stat64 info{};
		if(_stat64(child_full, &info) != 0)
			continue;

		if(FILE_ATTRIBUTE_DIRECTORY & find_data.dwFileAttributes)
		{
			walk_dir(pass, child_rel);
		}
		else if(FILE_ATTRIBUTE_REGULAR & find_data.dwFileAttributes)
		{
			handle_file(pass, child_full, rel_path, name, static_cast<u64>(info.st_size));
		}
	} while(FindNextFileA(handle, &find_data));

	FindClose(handle);
#else
	DIR* dir = opendir(dir_path);
	if(!dir)
	{
		fprintf(stderr, "asset_packer: failed to open directory %s\n", dir_path);
		pass.failed = true;
		return;
	}

	struct dirent* entry = nullptr;
	while((entry = readdir(dir)) != nullptr)
	{
		const char* name = entry->d_name;
		if(strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
			continue;

		char child_rel[4096];
		if(rel_path[0] != '\0')
		{
			const usize prefix_len = strlen(rel_path);
			const usize name_len = strlen(name);
			if(prefix_len + 1 + name_len >= sizeof(child_rel))
			{
				pass.failed = true;
				continue;
			}
			memcpy(child_rel, rel_path, prefix_len);
			child_rel[prefix_len] = '/';
			memcpy(child_rel + prefix_len + 1, name, name_len + 1);
		}
		else
		{
			const usize name_len = strlen(name);
			if(name_len >= sizeof(child_rel))
			{
				pass.failed = true;
				continue;
			}
			memcpy(child_rel, name, name_len + 1);
		}

		char child_full[4096];
		if(!make_full_path(child_full, sizeof(child_full), pass.root, child_rel))
		{
			pass.failed = true;
			continue;
		}

		struct stat info{};
		if(stat(child_full, &info) != 0)
			continue;

		if(S_ISDIR(info.st_mode))
		{
			walk_dir(pass, child_rel);
		}
		else if(S_ISREG(info.st_mode))
		{
			handle_file(pass, child_full, rel_path, name, static_cast<u64>(info.st_size));
		}
	}

	closedir(dir);
#endif
}

}

int main(int argc, char* argv[])
{
	if(argc < 3)
	{
		fprintf(stderr, "Usage: asset_packer <data_dir> <output_pkg>\n");
		return 1;
	}

	const char* data_dir = argv[1];
	const char* output_pkg = argv[2];

	walk_pass first{};
	first.root = data_dir;
	first.collect = false;
	walk_dir(first, "");
	if(first.failed)
		return 1;

	Arena arena{};
	const usize arena_capacity =
		static_cast<usize>(first.count * sizeof(PackedFile)) +
		static_cast<usize>(first.file_bytes) +
		static_cast<usize>(first.path_bytes) +
		static_cast<usize>(first.count * 32) +
		4096;
	arena_init(&arena, "packer", arena_capacity);

	Array<PackedFile> files = array_init<PackedFile>(&arena, static_cast<usize>(first.count));
	u8* file_data = arena_push<u8>(&arena, static_cast<usize>(first.file_bytes));

	walk_pass second{};
	second.root = data_dir;
	second.collect = true;
	second.files = &files;
	second.data = file_data;
	second.arena = &arena;
	walk_dir(second, "");
	if(second.failed || files.len != first.count)
	{
		arena_free(&arena);
		return 1;
	}

	FILE* pkg = fopen(output_pkg, "wb");
	if(!pkg)
	{
		fprintf(stderr, "asset_packer: failed to open %s for writing\n", output_pkg);
		arena_free(&arena);
		return 1;
	}

	PackageHeader header{};
	header.magic = 0x50474B50;
	header.version = 2;
	header.entry_count = files.len;
	header.index_offset = sizeof(PackageHeader);
	fwrite(&header, 1, sizeof(header), pkg);

	u64 data_offset = sizeof(PackageHeader) + files.len * sizeof(AssetEntry);
	for(usize i = 0; i < files.len; i++)
	{
		printf("Packing %s://" STR_PRI "\n", output_pkg, STR_FMT(files[i].rel_path));
		AssetEntry asset{};
		asset.id = fnv1a_hash(files[i].rel_path);
		asset.offset = data_offset;
		asset.size = files[i].size;
		asset.flags = 0;
		fwrite(&asset, 1, sizeof(asset), pkg);
		data_offset += files[i].size;
	}

	for(usize i = 0; i < files.len; i++)
	{
		if(files[i].size > 0)
			fwrite(files[i].data, 1, static_cast<size_t>(files[i].size), pkg);
	}
	fclose(pkg);

	printf("Packed %zu files into %s\n", files.len, output_pkg);
	arena_free(&arena);
	return 0;
}
