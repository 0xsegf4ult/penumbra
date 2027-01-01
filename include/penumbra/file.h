#pragma once

#include <penumbra/base.h>

namespace penumbra {

bool file_exists(String path);
bool file_is_regular(String path);
bool path_is_directory(String path);
bool directory_create_recursive(String path);

bool file_read_all(Arena* arena, String path, Slice<u8>* out, String* error = nullptr);
bool file_read_slice(Arena* arena, String path, u64 offset, usize length, Slice<u8>* out, String* error = nullptr);
bool file_write_all(String path, Slice<const u8> data, String* error = nullptr);

}
