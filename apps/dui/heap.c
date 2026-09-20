/* libdos by Zac Walker
 *
 * dui's allocator: the C runtime's malloc and free, which every library dui runs and the platform take their memory
 * from (dd's docs/memory.md, "The allocator"), counted so that an agent's diagnostics can say what is live.
 * The platform calls it from the loop's thread, from sys's pool while a frame is drawn and from the threads that post,
 * so its counts are sys's atomics. It is the one file of dui's that calls the C runtime's allocator, and alloc-sites
 * lists it (cmake/dui.cmake). */

#include "dui.h"

#include "libdesktop/sys/atomic.h"

#include <stdlib.h>

/* The allocator's counts, of every thread's allocations. */
typedef struct dui_heap_counts
{
	uintptr_t live_bytes;
	uintptr_t live_blocks;
	uintptr_t peak_bytes;
	uintptr_t refused;
} dui_heap_counts;

static dui_heap_counts heap;

static void* heap_alloc(void* ctx, size_t size)
{
	void* p;
	uintptr_t live;
	uintptr_t peak;
	(void)ctx;
	if (size == 0)
	{
		return NULL;
	}
	p = malloc(size);
	if (p == NULL)
	{
		(void)sys_atomic_add_uptr(&heap.refused, 1);
		return NULL;
	}
	live = sys_atomic_add_uptr(&heap.live_bytes, (uintptr_t)size) + (uintptr_t)size;
	(void)sys_atomic_add_uptr(&heap.live_blocks, 1);
	peak = sys_atomic_load_uptr(&heap.peak_bytes);
	while (live > peak)
	{
		/* A failed exchange reads the peak another thread left, which the loop compares again. */
		if (sys_atomic_compare_exchange_uptr(&heap.peak_bytes, &peak, live))
		{
			break;
		}
	}
	return p;
}

static void heap_free(void* ctx, void* p, size_t size)
{
	(void)ctx;
	if (p == NULL)
	{
		return;
	}
	free(p);
	(void)sys_atomic_add_uptr(&heap.live_bytes, (uintptr_t)0 - (uintptr_t)size);
	(void)sys_atomic_add_uptr(&heap.live_blocks, (uintptr_t)0 - (uintptr_t)1);
}

const dd_allocator* dui_heap(void)
{
	static const dd_allocator allocator = {heap_alloc, heap_free, NULL};
	return &allocator;
}

dui_heap_usage dui_heap_usage_now(void)
{
	dui_heap_usage usage;
	usage.live_bytes = (uint64_t)sys_atomic_load_uptr(&heap.live_bytes);
	usage.live_blocks = (uint64_t)sys_atomic_load_uptr(&heap.live_blocks);
	usage.peak_bytes = (uint64_t)sys_atomic_load_uptr(&heap.peak_bytes);
	usage.refused = (uint64_t)sys_atomic_load_uptr(&heap.refused);
	return usage;
}
