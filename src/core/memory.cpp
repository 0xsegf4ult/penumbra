#include <penumbra/base.h>
#include <stdlib.h>
#include <tracy/Tracy.hpp>

namespace penumbra
{

const char* tracypool_name = "heap_generic";

struct HeapAllocHeader {
	usize size;
	u32 tag_index;
	u32 magic;
};

static HeapStats g_heap_stats = {};
static HeapTagRecord g_heap_tags[64] = {};
static u32 g_heap_tag_count = 0;

static u32 heap_find_or_add_tag(String name)
{
	if(name.len == 0) 
		name = "Untagged";

	for(u32 i = 0; i < g_heap_tag_count; i++) {
		if(name == g_heap_tags[i].name)
			return i;
	}

	if(g_heap_tag_count < 64) {
		u32 idx = g_heap_tag_count++;
		g_heap_tags[idx].name = name;
		return idx;
	}

	return 0;
}

void* heap_allocate(usize size, String name)
{
	usize total = sizeof(HeapAllocHeader) + size;
	auto* hdr = (HeapAllocHeader*)malloc(total);
	PENUMBRA_ASSERT(hdr);

	u32 tag_idx = heap_find_or_add_tag(name);
	hdr->size = size;
	hdr->tag_index = tag_idx;
	hdr->magic = 0x48454150u;

	HeapTagRecord* tag = &g_heap_tags[tag_idx];
       	tag->live_bytes += size;
	tag->live_allocs++;
	if(tag->live_bytes > tag->peak_bytes)
		tag->peak_bytes = tag->live_bytes;	

	g_heap_stats.live_bytes += size;
	g_heap_stats.live_allocs++;
	g_heap_stats.total_allocs++;
	g_heap_stats.frame_allocs++;
	if(g_heap_stats.live_bytes > g_heap_stats.peak_bytes)
		g_heap_stats.peak_bytes = g_heap_stats.live_bytes;

	void* ptr = (u8*)hdr + sizeof(HeapAllocHeader);
	TracyAllocN(ptr, size, tracypool_name);
	return ptr;
}

void heap_free(void* ptr)
{
	if(!ptr)
		return;

	TracyFreeN(ptr, tracypool_name);
	
	auto* hdr = (HeapAllocHeader*)((u8*)ptr - sizeof(HeapAllocHeader));
	PENUMBRA_ASSERT(hdr->magic == 0x48454150u);
	hdr->magic = 0u;

	HeapTagRecord* tag = &g_heap_tags[hdr->tag_index];
	tag->live_bytes -= hdr->size;
	tag->live_allocs--;

	g_heap_stats.live_bytes -= hdr->size;
	g_heap_stats.live_allocs--;

	free(hdr);
}

void heap_stats_frame_mark()
{
	g_heap_stats.frame_allocs = 0;
}

HeapStats heap_stats_get()
{
	return g_heap_stats;
}

Slice<HeapTagRecord> heap_tags_get()
{
	return {g_heap_tags, g_heap_tag_count};
}

static Arena* arena_list_head = nullptr;
static Arena* arena_list_tail = nullptr;

void arena_register(Arena* arena, String name, Arena* parent)
{
	arena->name = name;
	arena->parent = parent;
	arena->high_water = arena->pos;
	arena->prev = arena_list_tail;
	arena->next = nullptr;

	if(arena_list_tail)
		arena_list_tail->next = arena;
	else
		arena_list_head = arena;

	arena_list_tail = arena;
}

void arena_unregister(Arena* arena)
{
	if(arena->prev)
		arena->prev->next = arena->next;
	else if(arena_list_head == arena)
		arena_list_head = arena->next;

	if(arena->next)
		arena->next->prev = arena->prev;
	else if(arena_list_tail == arena)
		arena_list_tail = arena->prev;

	arena->next = arena->prev = nullptr;
}

Arena* debug_arena_list()
{
	return arena_list_head;
}

struct thread_scratch {
	Arena arenas[2];
	bool initialized;
};

static thread_local thread_scratch t_scratch = {};

ArenaTemp scratch_begin(Slice<Arena*> conflicts)
{
	if(!t_scratch.initialized) {
		arena_init(&t_scratch.arenas[0], "scratch_0", 16 * 1024 * 1024);
		arena_init(&t_scratch.arenas[1], "scratch_1", 16 * 1024 * 1024);
		t_scratch.initialized = true;
	}

	for(usize i = 0; i < 2; i++) {
		Arena* candidate = &t_scratch.arenas[i];
       		bool has_conflict = false;
 		for(usize j = 0; j < conflicts.len; j++) {
			if(candidate == conflicts[j]) {
				has_conflict = true;
				break;
			}
		}
		
		if(!has_conflict)
			return arena_temp_begin(candidate);
	}		

	PENUMBRA_ASSERT(false && "Too many conflicting scratch arenas");
	return {};
}

}

void* operator new(size_t size)
{
	void* ptr = penumbra::heap_allocate(size, "operator new");
	return ptr;
}

void operator delete(void* ptr) noexcept
{
	penumbra::heap_free(ptr);
}

void* operator new[](size_t size)
{
	void* ptr = penumbra::heap_allocate(size, "operator new");
	return ptr;
}

void operator delete[](void* ptr) noexcept
{
	penumbra::heap_free(ptr);
}
