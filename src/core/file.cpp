#include <penumbra/file.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <direct.h>
#endif

namespace penumbra
{

namespace
{

bool path_to_buffer(String path, char* buffer, usize capacity)
{
	if(path.len == 0 || path.len >= capacity)
		return false;

	memcpy(buffer, path.data, path.len);
	buffer[path.len] = '\0';
	return true;
}

void set_error(String* error, String message)
{
	if(error)
		*error = message;
}

#if defined(_WIN32)
using stat_t = struct _stat64;
int platform_stat(const char* path, stat_t* out) { return _stat64(path, out); }
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#else
using stat_t = struct stat;
int platform_stat(const char* path, stat_t* out) { return stat(path, out); }
#endif

}

bool file_exists(String path)
{
	char buffer[4096];
	if(!path_to_buffer(path, buffer, sizeof(buffer)))
		return false;

	stat_t info{};
	return platform_stat(buffer, &info) == 0;
}

bool file_is_regular(String path)
{
	char buffer[4096];
	if(!path_to_buffer(path, buffer, sizeof(buffer)))
		return false;

	stat_t info{};
	return platform_stat(buffer, &info) == 0 && S_ISREG(info.st_mode);
}

bool path_is_directory(String path)
{
	char buffer[4096];
	if(!path_to_buffer(path, buffer, sizeof(buffer)))
		return false;

	stat_t info{};
	return platform_stat(buffer, &info) == 0 && S_ISDIR(info.st_mode);
}

bool directory_create_recursive(String path)
{
	char buffer[4096];
	if(!path_to_buffer(path, buffer, sizeof(buffer)))
		return false;

	for(usize i = 1; i < path.len; i++)
	{
		if(buffer[i] != '/' && buffer[i] != '\\')
			continue;

		const char saved = buffer[i];
		buffer[i] = '\0';
		if(buffer[0] != '\0')
		{
#if defined(_WIN32)
			_mkdir(buffer);
#else
			mkdir(buffer, 0755);
#endif
		}
		buffer[i] = saved;
	}

#if defined(_WIN32)
	if(_mkdir(buffer) != 0 && errno != EEXIST)
		return false;
#else
	if(mkdir(buffer, 0755) != 0 && errno != EEXIST)
		return false;
#endif

	return path_is_directory(path);
}

bool file_read_all(Arena* arena, String path, Slice<u8>* out, String* error)
{
	char buffer[4096];
	if(!path_to_buffer(path, buffer, sizeof(buffer)))
	{
		set_error(error, "invalid path");
		return false;
	}

	FILE* file = fopen(buffer, "rb");
	if(!file)
	{
		set_error(error, "failed to open file for reading");
		return false;
	}

	if(fseek(file, 0, SEEK_END) != 0)
	{
		fclose(file);
		set_error(error, "failed to seek file");
		return false;
	}

	const long size = ftell(file);
	if(size < 0)
	{
		fclose(file);
		set_error(error, "failed to determine file size");
		return false;
	}

	rewind(file);
	u8* data = nullptr;
	if(size > 0)
	{
		data = arena_push<u8>(arena, static_cast<usize>(size));
		if(fread(data, 1, static_cast<usize>(size), file) != static_cast<usize>(size))
		{
			fclose(file);
			set_error(error, "failed to read file");
			return false;
		}
	}

	fclose(file);
	if(out)
		*out = {data, static_cast<usize>(size)};
	return true;
}

bool file_read_slice(Arena* arena, String path, u64 offset, usize length, Slice<u8>* out, String* error)
{
	char buffer[4096];
	if(!path_to_buffer(path, buffer, sizeof(buffer)))
	{
		set_error(error, "invalid path");
		return false;
	}

	FILE* file = fopen(buffer, "rb");
	if(!file)
	{
		set_error(error, "failed to open file for reading");
		return false;
	}

	if(fseek(file, static_cast<long>(offset), SEEK_SET) != 0)
	{
		fclose(file);
		set_error(error, "failed to seek file");
		return false;
	}

	u8* data = nullptr;
	if(length > 0)
	{
		data = arena_push<u8>(arena, length);
		if(fread(data, 1, length, file) != length)
		{
			fclose(file);
			set_error(error, "failed to read file slice");
			return false;
		}
	}

	fclose(file);
	if(out)
		*out = {data, length};
	return true;
}

bool file_write_all(String path, Slice<const u8> data, String* error)
{
	char buffer[4096];
	if(!path_to_buffer(path, buffer, sizeof(buffer)))
	{
		set_error(error, "invalid path");
		return false;
	}

	FILE* file = fopen(buffer, "wb");
	if(!file)
	{
		set_error(error, "failed to open file for writing");
		return false;
	}

	if(data.len > 0 && fwrite(data.data, 1, data.len, file) != data.len)
	{
		fclose(file);
		set_error(error, "failed to write file");
		return false;
	}

	if(fclose(file) != 0)
	{
		set_error(error, "failed to close file");
		return false;
	}

	return true;
}

}
