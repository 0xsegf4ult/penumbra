#include <penumbra/base.h>
#include <penumbra/fmt.h>

namespace penumbra
{

const char* str_to_cstr(Arena* arena, String str)
{
	char* dst = arena_push<char>(arena, str.len + 1);
       	if(str.len > 0)
		memcpy(dst, str.data, str.len);

	dst[str.len] = '\0';
	return dst;
}	

String str_push_copy(Arena* arena, String str) 
{
    if (!str.data || str.len == 0) {
        return String{nullptr, 0};
    }
 
    char* dst = (char*)arena_push_raw(arena, str.len + 1);
    __builtin_memcpy(dst, str.data, str.len);
    dst[str.len] = '\0';
    return String{dst, str.len};
}

String str_push_copy(Arena* arena, const char* cstr) 
{
    if (!cstr) {
        return String{nullptr, 0};
    }
 
    usize len = __builtin_strlen(cstr);
    return str_push_copy(arena, String{cstr, len});
}

String str_pushfv(Arena* arena, const char* fmt, va_list args)
{
	va_list args_copy;
	va_copy(args_copy, args);
	int len = stbsp_vsnprintf(nullptr, 0, fmt, args_copy);
	va_end(args_copy);

	if(len <= 0) return {};

	char* dst = (char*)arena_push_raw(arena, (usize)len + 1);
	stbsp_vsnprintf(dst, len + 1, fmt, args);
	return {dst, (usize)len};
}

String str_pushf(Arena* arena, const char* fmt, ...)
{
	va_list args;
	va_start(args, fmt);
	String res = str_pushfv(arena, fmt, args);
	va_end(args);
	return res;
}

int str_cmp(String a, String b) 
{
	usize min_len = (a.len < b.len) ? a.len : b.len;
	if (min_len > 0 && a.data != b.data) {
    		int cmp = __builtin_memcmp(a.data, b.data, min_len);
   		if (cmp != 0) 
			return cmp;
    	}

	return (a.len > b.len) - (a.len < b.len);
}

usize str_find_first_of(String s, String chars, usize pos)
{
	if(chars.len == 0)
		return STR_NPOS;

	for(usize i = pos; i < s.len; i++) {
		for(usize j = 0; j < chars.len; j++) {
			if(s.data[i] == chars.data[j])
				return i;
		}
	}

	return STR_NPOS;
}

usize str_find_first_not_of(String s, String chars, usize pos)
{
	for(usize i = pos; i < s.len; i++) {
		bool found = false;
		for(usize j = 0; j < chars.len; j++) {
			if(s.data[i] == chars.data[j]) {
				found = true;
				break;
			}
		}

		if(!found)
			return i;
	}

	return STR_NPOS;
}

usize str_find_char(String s, char c, usize pos) 
{
    for (usize i = pos; i < s.len; ++i) {
        if (s.data[i] == c) return i;
    }
    return STR_NPOS;
}

usize str_rfind_char(String str, char c)
{                       
        for(usize i = str.len; i > 0; i--) {
                if(str.data[i - 1] == c)
                        return i - 1;
        }
        return STR_NPOS; 
}

usize str_find(String haystack, String needle, usize pos)
{
        if(needle.len == 0)
                return pos <= haystack.len ? pos : STR_NPOS;
        if(haystack.len < needle.len)
                return STR_NPOS;
                
        for(usize i = pos; i + needle.len <= haystack.len; i++) {
                if(memcmp(haystack.data + i, needle.data, needle.len) == 0)
                        return i;
        }               
        
        return STR_NPOS;
}                       
                        
bool str_starts_with(String str, String prefix)
{
        if(str.len < prefix.len)
                return false;

	return prefix.len == 0 || memcmp(str.data, prefix.data, prefix.len) == 0;
}

StringBuilder str_builder_init(Arena* arena, usize initial_cap)
{
	return {arena, array_init<char>(arena, initial_cap)};
}

void str_builder_appendf(StringBuilder* b, const char* fmt, ...)
{
	va_list args;
	va_start(args, fmt);
	int needed = stbsp_vsnprintf(nullptr, 0, fmt, args);
	va_end(args);

	if(needed <= 0)
		return;

	char* dst = array_push_uninit(&b->data, (usize)needed + 1);
	va_start(args, fmt);
	stbsp_vsnprintf(dst, (usize)needed + 1, fmt, args);
	va_end(args);

	b->data.len--;
}

String str_builder_commit(StringBuilder* b, bool null_term)
{
	if(null_term) {
		char* end = array_push_uninit(&b->data, 1);
		*end = '\0';
		b->data.len -= 1;
	}

	return {b->data.data, b->data.len};
}

}
