#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <type_traits>

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s8 = int8_t;
using s16 = int16_t;
using s32 = int32_t;
using s64 = int64_t;
using f32 = float;
using f64 = double;
using usize = size_t;
using ssize = ptrdiff_t;

#if defined(_MSC_VER)
	#define debug_break() __debugbreak()
#else
	#define debug_break() __builtin_trap()
#endif

#if !defined(NDEBUG)
	bool penumbra_assert_fail(const char* expr, const char* file, int line);

	#define PENUMBRA_ASSERT(expr)	\
        	do { \
			if (!(expr)) { \
				if(penumbra_assert_fail(#expr, __FILE__, __LINE__)) { \
					debug_break(); \
				} \
			} \
		} while (0)
#else
	#define PENUMBRA_ASSERT(...) ((void)0)
#endif

#define align_up(x, a) (((x) + ((a) - 1)) & ~((a) - 1))
#define assert_size(T, sz) static_assert(sizeof(T) == sz, #T " changed size")

namespace penumbra
{

template <typename T>
struct Slice {
	T* data = nullptr;
	usize len = 0;

	constexpr T& operator[](usize i) const { return data[i]; }
	constexpr T* begin() const { return data; }
	constexpr T* end() const { return data + len; }
	constexpr explicit operator bool() const { return data != nullptr && len > 0; }
};

using StringU8 = Slice<const u8>;
constexpr StringU8 stru8(u8* data, usize len) { return {data, len}; }

template <u64 N>
constexpr StringU8 stru8_lit(const char (&s)[N]) { return {(const u8 *)s, N - 1}; }

struct Arena {
    u8*   base = nullptr;
    usize size = 0;
    usize pos  = 0;
};

inline Arena arena_init(void* buffer, usize size) 
{
    return { (u8*)buffer, size, 0 };
}

inline Arena arena_alloc(usize size) 
{
    u8* mem = (u8*)malloc(size);
    PENUMBRA_ASSERT(mem != nullptr);
    return { mem, size, 0 };
}

inline void arena_free(Arena* a) 
{
    free(a->base);
    *a = {};
}

inline void* arena_push_raw(Arena* a, usize bytes, usize align = 16) 
{
    usize offset = align_up(a->pos, align);
    PENUMBRA_ASSERT(offset + bytes <= a->size);
    void* ptr = a->base + offset;
    a->pos = offset + bytes;
    return memset(ptr, 0, bytes);
}

template <typename T>
inline T* arena_push(Arena* a, usize count = 1) 
{
    return (T*)arena_push_raw(a, sizeof(T) * count, alignof(T));
}

template <typename T>
inline Slice<T> arena_push_slice(Arena* a, usize count) 
{
    return { arena_push<T>(a, count), count };
}

inline void arena_reset(Arena* a) { a->pos = 0; }

template <typename T>
struct Array {
    static_assert(std::is_trivially_copyable_v<T>, "Array<T> requires T to be a POD type");

    T*    data = nullptr;
    usize len  = 0;
    usize cap  = 0;

    constexpr T& operator[](usize i) { PENUMBRA_ASSERT(i < len); return data[i]; }
    constexpr T& operator[](usize i) const { PENUMBRA_ASSERT(i < len); return data[i]; }
    constexpr T* begin() const { return data; }
    constexpr T* end()   const { return data + len; }
    constexpr operator Slice<T>() const { return {data, len}; }
};

template <typename T>
inline T* array_push(Array<T>* arr, Arena* a, const T& val = {}) 
{
    if (arr->len == arr->cap) {
        usize new_cap = arr->cap ? arr->cap * 2 : 8;
        if ((u8*)(arr->data + arr->cap) == a->base + a->pos) {
            arena_push<T>(a, new_cap - arr->cap);
        } else {
            T* next = arena_push<T>(a, new_cap);
            if (arr->len) memcpy(next, arr->data, arr->len * sizeof(T));
            arr->data = next;
        }
        arr->cap = new_cap;
    }
    arr->data[arr->len] = val;
    return &arr->data[arr->len++];
}

template <typename T>
inline T array_pop(Array<T>* arr) { PENUMBRA_ASSERT(arr->len > 0); return arr->data[--arr->len]; }


}

