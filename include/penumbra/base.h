#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <initializer_list>

template <typename T, typename U> inline constexpr bool is_same_v = false;
template <typename T>             inline constexpr bool is_same_v<T, T> = true;

template <typename T>
inline constexpr bool is_trivially_copyable_v = __is_trivially_copyable(T);

template <typename T>
inline constexpr bool is_trivial_v = __is_trivial(T);

template <typename T>
inline constexpr bool is_standard_layout_v = __is_standard_layout(T);

template <typename T>
inline constexpr bool is_pod_v = __is_trivial(T) && __is_standard_layout(T);

void consteval_string_literal_must_be_null_terminated();

template <typename T>
struct TypeIdentity { using Type = T; };

template <typename T>
using TypeIdentityT = typename TypeIdentity<T>::Type;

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

#define USIZE_MAX SIZE_MAX

#if defined(_MSC_VER)
	#define debug_break() __debugbreak()
#else
	#define debug_break() __builtin_trap()
#endif

#if !defined(PENUMBRA_NDEBUG)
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
	#define PENUMBRA_ASSERT(expr) ((void)(expr))
#endif

#if defined(__clang__)
	#define LIFETIME_BOUND [[clang::lifetimebound]]
#elif defined(_MSC_VER)
	#define LIFETIME_BOUND [[msvc::lifetimebound]]
#else
	#define LIFETIME_BOUND
#endif

#if defined(_MSC_VER) && !defined(__clang__)
	#define UNREACHABLE_HINT() __assume(false)
#elif defined(__GNUC__) || defined(__clang__)
	#define UNREACHABLE_HINT() __builtin_unreachable()
#else
	#define UNREACHABLE_HINT()
#endif

#if !defined(NDEBUG)
	#define penumbra_unreachable() do { debug_break(); UNREACHABLE_HINT(); } while(0)
#else
	#define penumbra_unreachable() UNREACHABLE_HINT()
#endif

#define align_up(x, a) (((x) + ((a) - 1)) & ~((a) - 1))
#define assert_size(T, sz) static_assert(sizeof(T) == sz, #T " changed size")

namespace penumbra {

inline constexpr usize STR_NPOS = USIZE_MAX;
#define STR_PRI "%.*s"
#define STR_FMT(s) (s32)((&(s))->len), ((&(s))->data)

template <typename T>
struct Slice {
	T* data = nullptr;
	usize len = 0;

	constexpr Slice() = default;
	constexpr Slice(T* data, usize len) : data(data), len(len) {}

	template <typename U> requires is_same_v<T, const U>
	constexpr Slice(Slice<U> other) : data(other.data), len(other.len) {}

	template <usize N> requires is_same_v<T, const char>
	consteval Slice(const char (&lit)[N]) : data(lit), len(N - 1) 
	{
		if(lit[N - 1] != '\0')
			consteval_string_literal_must_be_null_terminated();
	}

	template <usize N> requires (!is_same_v<T, const char>)
	constexpr Slice(T (&arr)[N]) : data(arr), len(N) {}

	constexpr Slice(std::initializer_list<__remove_const(T)> list)
		requires __is_const(T)
		: data(list.begin()), len(list.size()) {}

	constexpr T& operator[](usize i) const { return data[i]; }
	constexpr T* begin() const { return data; }
	constexpr T* end() const { return data + len; }
	constexpr T& back() const { PENUMBRA_ASSERT(len > 0); return data[len - 1]; }
	constexpr explicit operator bool() const { return data != nullptr && len > 0; }

	constexpr void remove_prefix(usize n)
	{
		PENUMBRA_ASSERT(n <= len);
		data += n;
		len -= n;
	}

	constexpr void remove_suffix(usize n)
	{
		PENUMBRA_ASSERT(n <= len);
		len -= n;
	}
};

using String = Slice<const char>;

struct HeapStats {
	usize live_bytes;
	usize peak_bytes;
	usize live_allocs;
	usize total_allocs;
	usize frame_allocs;
};

struct HeapTagRecord {
	String name;
	usize live_bytes;
	usize peak_bytes;
	usize live_allocs;
};

struct Arena {
    u8*   base = nullptr;
    usize size = 0;
    usize pos  = 0;
    usize high_water;
    String name;

    // Memory stats/debug
    Arena* parent;
    Arena* next;
    Arena* prev;    
};

struct ArenaTemp {
	Arena* arena;
	usize pos;
};

template <typename T>
struct Array {
    static_assert(is_trivially_copyable_v<T>, "Array<T> requires T to be a POD type");

    Arena* arena = nullptr;
    T*    data = nullptr;
    usize len  = 0;
    usize cap  = 0;

    constexpr T& operator[](usize i) { PENUMBRA_ASSERT(i < len); return data[i]; }
    constexpr T& operator[](usize i) const { PENUMBRA_ASSERT(i < len); return data[i]; }
    constexpr T* begin() const { return data; }
    constexpr T* end()   const { return data + len; }
    constexpr T& back() const { PENUMBRA_ASSERT(len > 0); return data[len - 1]; }
    constexpr operator Slice<T>() const { return {data, len}; }
};

template <typename T>
struct PoolSlot {
	static_assert(__is_trivially_copyable(T));
	u16 generation;
	u16 _pad;
	union {
		T data;
		u32 next_free;
	};
};

template <typename T>
struct Pool {
	Array<PoolSlot<T>> slots;
	u32 first_free = UINT32_MAX;
	u32 live_count = 0;
};

struct StringBuilder {
	Arena* arena;
	Array<char> data;
};

u64 time_ns();

constexpr u64 ns_from_ms(u64 ms) { return ms * 1000000ull; }
constexpr u64 us_from_ms(u64 us) { return us * 1000ull; }
constexpr f64 sec_from_ns(u64 ns) { return (f64)ns * 1e-9; }
constexpr f64 ms_from_ns(u64 ns) { return (f64)ns * 1e-6; }

[[noreturn]] void panic(const char* fmt, ...);
void* heap_allocate(usize size, String name);
void heap_free(void* ptr);
void heap_stats_frame_mark();
HeapStats heap_stats_get();
Slice<HeapTagRecord> heap_tags_get();

void arena_register(Arena* arena, String name, Arena* parent);
void arena_unregister(Arena* arena);
Arena* debug_arena_list();

inline void arena_init(Arena* arena, String name, usize capacity)
{
	arena->base = (u8*)heap_allocate(capacity, "Arena");
	arena->size = capacity;
	arena->pos = 0;
	arena_register(arena, name, nullptr);
}

inline void arena_free(Arena* a) 
{
    arena_unregister(a);
    heap_free(a->base);
    *a = {};
}

inline void* arena_push_raw(Arena* a, usize bytes, usize align = 16) 
{
    usize offset = align_up(a->pos, align);
    PENUMBRA_ASSERT(offset + bytes <= a->size);
    void* ptr = a->base + offset;
    a->pos = offset + bytes;
    if(a->pos > a->high_water)
	    a->high_water = a->pos;

    return memset(ptr, 0, bytes);
}

inline void arena_carve(Arena* arena, Arena* parent, String name, usize capacity)
{
	arena->base = (u8*)arena_push_raw(parent, capacity, 16);
       	arena->size = capacity;
	arena->pos = 0;
	arena_register(arena, name, parent);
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

inline ArenaTemp arena_temp_begin(Arena* arena)
{
	return {arena, arena->pos};
}

inline void arena_temp_end(ArenaTemp temp)
{
	PENUMBRA_ASSERT(temp.arena != nullptr);
	PENUMBRA_ASSERT(temp.pos <= temp.arena->pos);
	temp.arena->pos = temp.pos;
}

ArenaTemp scratch_begin(Slice<Arena*> conflicts);
#define scratch_end(temp) arena_temp_end(temp)
inline ArenaTemp scratch_get() { return scratch_begin({}); }


int str_cmp(String a, String b);

constexpr bool operator==(String a, String b)
{
	if(a.len != b.len)
		return false;

	if(a.data == b.data || a.len == 0)
		return true;

	for(usize i = 0; i < a.len; i++) {
		if(a.data[i] != b.data[i])
			return false;
	}

	return true;
}

constexpr bool operator<(String a, String b) { return str_cmp(a, b) < 0; }
constexpr bool operator>(String a, String b) { return str_cmp(a, b) > 0; }
constexpr bool operator<=(String a, String b) { return str_cmp(a, b) <= 0; }
constexpr bool operator>=(String a, String b) { return str_cmp(a, b) >= 0; }

constexpr String str_from_cstr(const char* cstr)
{
	if(!cstr)
		return String{};

#if defined(__clang__) || defined(__GNUC__)
	return String{cstr, __builtin_strlen(cstr)};
#else
	usize len = 0;
	while(cstr[len] != '\0')
		len++;
	return String{cstr, len};
#endif
}

const char* str_to_cstr(Arena* arena, String str);
String str_push_copy(Arena* arena, String str);
String str_push_copy(Arena* arena, const char* cstr);
String str_pushfv(Arena* arena, const char* fmt, va_list args);
String str_pushf(Arena* arena, const char* fmt, ...);

constexpr String str_substr(String s, usize start, usize count = USIZE_MAX) 
{
    if (start >= s.len) 
    {
        return String{};
    }

    usize avail = s.len - start;
    usize len = (count < avail) ? count : avail;
    return String{ s.data + start, len };
}

constexpr String string_skip(String s, usize n) {
    return (n >= s.len) ? String{} : String{ s.data + n, s.len - n };
}

constexpr String str_take(String s, usize n) {
    return (n >= s.len) ? s : String{ s.data, n };
}

usize str_find_first_of(String s, String chars, usize pos = 0);
usize str_find_first_not_of(String s, String chars, usize pos = 0);
usize str_find_char(String s, char c, usize pos = 0);
usize str_rfind_char(String str, char c);
usize str_find(String haystack, String needle, usize pos = 0);
bool str_starts_with(String str, String prefix);

StringBuilder str_builder_init(Arena* arena, usize initial_cap = 256);
void str_builder_appendf(StringBuilder* b, const char* fmt, ...);
String str_builder_commit(StringBuilder* b, bool null_term = false);

template <typename T>
Array<T> array_init(Arena* arena, usize initial_cap = 0)
{
	Array<T> out = {arena, nullptr, 0, 0};
	if(initial_cap) {
		out.data = arena_push<T>(arena, initial_cap);
		out.cap = initial_cap;
	}
	return out;
}

template <typename T>
inline T* array_push_uninit(Array<T>* arr, usize count)
{
	if(count == 0) return arr->data + arr->len;

	usize req = arr->len + count;
	if(req > arr->cap) {
		usize new_cap = arr->cap ? arr->cap * 2 : 8;
		while(new_cap < req) {
			new_cap *= 2;
		}

		if(arr->data && (u8*)(arr->data + arr->cap) == arr->arena->base + arr->arena->pos) {
			arena_push<T>(arr->arena, new_cap - arr->cap);
		} else {
			T* next = arena_push<T>(arr->arena, new_cap);
			if(arr->len) 
				memcpy(next, arr->data, arr->len * sizeof(T));
			arr->data = next;
		}
		arr->cap = new_cap;
	}

	T* dst = arr->data + arr->len;
	arr->len += count;
	return dst;
}

template <typename T>
inline T* array_push(Array<T>* arr, const TypeIdentityT<T>& val = {}) 
{
	T* dst = array_push_uninit(arr, 1);
	*dst = val;
	return dst;
}

template <typename T>
inline T array_pop(Array<T>* arr) { PENUMBRA_ASSERT(arr->len > 0); return arr->data[--arr->len]; }

template <typename T>
Pool<T> pool_init(Arena* arena, usize initial_cap)
{
	Pool<T> out = {};
	out.slots = array_init<PoolSlot<T>>(arena, initial_cap + 1);
	PoolSlot<T>* null = array_push(&out.slots, {});
	null->generation = 0;
	out.first_free = UINT32_MAX;
	out.live_count = 0;
	return out;
}

template <typename T>
u32 pool_alloc(Pool<T>* pool, const TypeIdentityT<T>& val = {})
{
	u32 index;
	PoolSlot<T>* slot;

	if(pool->first_free != UINT32_MAX) {
		index = pool->first_free;
		slot = &pool->slots[index];
		pool->first_free = slot->next_free;
	} else {
		index = (u32)pool->slots.len;
		PENUMBRA_ASSERT(index < UINT16_MAX);
		slot = array_push(&pool->slots, {});
		slot->generation = 1;
	}

	slot->data = val;
	pool->live_count++;
	return ((u32)slot->generation << 16) | index;
}

template <typename T>
T* pool_get(Pool<T>* pool, u32 handle) 
{
	u32 index = handle & 0xFFFFu;
	u16 gen = (u16)(handle >> 16);
	PENUMBRA_ASSERT(index != 0 && index < pool->slots.len);

	PoolSlot<T>* slot = &pool->slots[index];
	PENUMBRA_ASSERT(slot->generation == gen);
	
	return &slot->data;
}

template <typename T>
void pool_free(Pool<T>* pool, u32 handle)
{
	u32 index = handle & 0xFFFFu;
	u16 gen = (u16)(handle >> 16);
	PENUMBRA_ASSERT(index > 0 && index < pool->slots.len);

	PoolSlot<T>* slot = &pool->slots[index];
	PENUMBRA_ASSERT(slot->generation == gen);

	slot->generation++;
	if(slot->generation == 0)
		slot->generation = 1;

	slot->next_free = pool->first_free;
	pool->first_free = index;
	pool->live_count--;
}


template <typename T, typename Less>
void slice_sort(Slice<T> s, Less less) 
{
    static constexpr size_t gaps[] = {701, 301, 132, 57, 23, 10, 4, 1};
    for(usize g : gaps) {
        for (usize i = g; i < s.len; ++i) {
            T tmp = s.data[i];
            usize j = i;
            while (j >= g && less(tmp, s.data[j - g])) {
                s.data[j] = s.data[j - g];
                j -= g;
            }
            s.data[j] = tmp;
        }
    }
}

}

