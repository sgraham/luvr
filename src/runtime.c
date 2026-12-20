// mmap()'s flags are only declared with -std=c11 if this is defined.
#if defined(__linux__)
#define _DEFAULT_SOURCE
#endif

#include "runtime.h"

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/mman.h>
#include <unistd.h>
#endif

// The layouts that luv code shares with the runtime. test/runtime_layout.luv
// prints the prelude's side.
static_assert(sizeof(LuvArenaState) == 40, "_ArenaState's size");
static_assert(offsetof(LuvArenaState, aligned_next) == 0, "_ArenaState._aligned_next");
static_assert(offsetof(LuvArenaState, end) == 8, "_ArenaState._end");
static_assert(offsetof(LuvArenaState, exact_next) == 16, "_ArenaState._exact_next");
static_assert(offsetof(LuvArenaState, base) == 24, "_ArenaState._base");
static_assert(offsetof(LuvArenaState, limit) == 32, "_ArenaState._limit");
// Emitted code reads and writes the current arena here.
static_assert(offsetof(LuvContext, arena) == 0, "LuvContext.arena");

#if defined(_MSC_VER)
#define RT_NORETURN __declspec(noreturn)
// Unlike __debugbreak(), this can't be continued, so it's noreturn. A debugger
// still stops at it.
#define RT_TRAP() __fastfail(FAST_FAIL_FATAL_APP_EXIT)
#else
#define RT_NORETURN __attribute__((noreturn))
#define RT_TRAP() __builtin_trap()
#endif

static void rt_write_stderr(const char* s) {
#if defined(_WIN32)
  DWORD written;
  WriteFile(GetStdHandle(STD_ERROR_HANDLE), s, (DWORD)strlen(s), &written, NULL);
#else
  // Nothing can be done if stderr can't be written, so the result is ignored.
  ssize_t ignored = write(2, s, strlen(s));
  (void)ignored;
#endif
}

// Every failure in the runtime ends here. func is the runtime function that
// failed, or null if it doesn't matter which.
static RT_NORETURN void rt_fail(const char* func, const char* msg) {
  rt_write_stderr("luv: ");
  if (func) {
    rt_write_stderr(func);
    rt_write_stderr(": ");
  }
  rt_write_stderr(msg);
  rt_write_stderr("\n");
  RT_TRAP();
}

#if LUV_RT_DEBUG
// Newly committed memory is filled with this, so that code that relies on
// allocations being zeroed fails.
#define RT_ALLOC_FILL 0xA5
// Released arenas are filled with this, so that a pointer into one that's used
// afterwards reads values that are obviously wrong.
#define RT_STALE_FILL 0xDD
#endif

// Returns a range of size bytes of address space, none of which is usable until
// it's committed.
static uint8_t* rt_reserve(uint64_t size) {
#if defined(_WIN32)
  void* mem = VirtualAlloc(NULL, size, MEM_RESERVE, PAGE_NOACCESS);
#else
  void* mem = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
  if (mem == MAP_FAILED) {
    mem = NULL;
  }
#endif
  if (!mem) {
    rt_fail(NULL, "Out of address space.");
  }
  return (uint8_t*)mem;
}

// Makes mem[0..size) of a reserved range readable and writable. Committing is
// explicit on every platform, so that writing past what's committed always
// faults.
static void rt_commit(uint8_t* mem, uint64_t size) {
#if defined(_WIN32)
  bool ok = VirtualAlloc(mem, size, MEM_COMMIT, PAGE_READWRITE) != NULL;
#else
  bool ok = mprotect(mem, size, PROT_READ | PROT_WRITE) == 0;
#endif
  if (!ok) {
    rt_fail(NULL, "Out of memory.");
  }
#if LUV_RT_DEBUG
  memset(mem, RT_ALLOC_FILL, size);
#endif
}

// The context isn't in an arena, since luv code can release the arena that's
// current when main starts.
static LuvContext rt_context;
LuvContext* luv_context;

// Released arenas' ranges are on a list, through a record that's stored just
// after each one's LuvArenaState. That's in the first committed step, which a
// range always has.
typedef struct RtFreeArena {
  struct RtFreeArena* next;
  // The end of what the range has committed.
  uint8_t* end;
} RtFreeArena;

static RtFreeArena* rt_free_arenas;

LuvArenaState* luv_arena_new(void) {
  uint8_t* base;
  uint8_t* end;
  if (rt_free_arenas) {
    RtFreeArena* released = rt_free_arenas;
    rt_free_arenas = released->next;
    base = (uint8_t*)released - sizeof(LuvArenaState);
    end = released->end;
  } else {
    base = rt_reserve(LUV_ARENA_RESERVE);
    rt_commit(base, LUV_ARENA_COMMIT);
    end = base + LUV_ARENA_COMMIT;
  }
  LuvArenaState* arena = (LuvArenaState*)base;
  arena->aligned_next = base + sizeof(LuvArenaState);
  arena->end = end;
  arena->exact_next = base + sizeof(LuvArenaState);
  arena->base = base;
  arena->limit = base + LUV_ARENA_RESERVE;
  return arena;
}

#if LUV_RT_DEBUG
// A released arena's LuvArenaState has been filled, so its base no longer
// points at itself.
static void rt_check_live(LuvArenaState* arena, const char* func) {
  if (arena->base != (uint8_t*)arena) {
    rt_fail(func, "the arena is released");
  }
}
#endif

void luv_arena_release(LuvArenaState* arena) {
  uint8_t* base = arena->base;
  uint8_t* end = arena->end;
#if LUV_RT_DEBUG
  rt_check_live(arena, "luv_arena_release");
#endif
  if (arena == luv_context->scratch[0] || arena == luv_context->scratch[1]) {
    rt_fail("luv_arena_release", "the arena is a scratch arena");
  }
#if LUV_RT_DEBUG
  memset(base, RT_STALE_FILL, (size_t)(end - base));
#endif
  RtFreeArena* released = (RtFreeArena*)(base + sizeof(LuvArenaState));
  released->next = rt_free_arenas;
  released->end = end;
  rt_free_arenas = released;
}

LuvContext* luv_context_init(void) {
  rt_context.arena = luv_arena_new();
  rt_context.scratch[0] = luv_arena_new();
  rt_context.scratch[1] = luv_arena_new();
  luv_context = &rt_context;
  return luv_context;
}

LuvArenaState* luv_scratch_arena(void) {
  if (luv_context->arena == luv_context->scratch[0]) {
    return luv_context->scratch[1];
  }
  return luv_context->scratch[0];
}

void luv_arena_reset_top(LuvArenaState* arena, uint8_t* aligned_next, uint8_t* exact_next) {
#if LUV_RT_DEBUG
  memset(aligned_next, RT_STALE_FILL, (size_t)(arena->aligned_next - aligned_next));
#endif
  arena->aligned_next = aligned_next;
  arena->exact_next = exact_next;
}

static uint8_t* rt_align_up(uint8_t* p, int64_t align) {
  return (uint8_t*)(((uintptr_t)p + (uintptr_t)align - 1) & ~((uintptr_t)align - 1));
}

// Returns the number of bytes in count values of size bytes each.
static int64_t rt_alloc_size(const char* func, int64_t count, int64_t size) {
  if (count < 0) {
    rt_fail(func, "negative count");
  }
  if (size != 0 && count > INT64_MAX / size) {
    rt_fail(func, "too large");
  }
  return count * size;
}

// Commits the arena up to at least end.
static void rt_arena_commit(const char* func, LuvArenaState* arena, uint8_t* end) {
#if LUV_RT_DEBUG
  // A released arena's filled aligned_next is past its filled end once it's
  // aligned, so every allocation from one commits, and the check is only needed
  // here, off the fast path.
  rt_check_live(arena, func);
#endif
  end = rt_align_up(end, LUV_ARENA_COMMIT);
  if (end > arena->limit) {
    rt_fail(func, "the arena is full");
  }
  rt_commit(arena->end, (uint64_t)(end - arena->end));
  arena->end = end;
}

// Moves the arena's aligned next to end, rounded up so that it stays 8-aligned,
// and commits up to it.
static void rt_arena_bump(const char* func, LuvArenaState* arena, uint8_t* end) {
  uint8_t* next = rt_align_up(end, 8);
  if (next > arena->end) {
    rt_arena_commit(func, arena, next);
  }
  arena->aligned_next = next;
}

// Returns space for count values of size bytes each from the current arena, and
// sets *num_bytes to its size.
static uint8_t* rt_arena_alloc(const char* func,
                               int64_t count,
                               int64_t size,
                               int64_t align,
                               int64_t* num_bytes) {
  *num_bytes = rt_alloc_size(func, count, size);
  LuvArenaState* arena = luv_context->arena;
  uint8_t* start = rt_align_up(arena->aligned_next, align);
  rt_arena_bump(func, arena, start + *num_bytes);
  return start;
}

// Returns whether a block that ends at end is at the top of the arena. ALLOC
// doesn't set exact_next, but any allocation of at least one byte moves
// aligned_next past exact_next rounded up.
static bool rt_arena_is_top(LuvArenaState* arena, uint8_t* end) {
  return end == arena->exact_next && rt_align_up(arena->exact_next, 8) == arena->aligned_next;
}

uint8_t* luv_alloc_resize(uint8_t* old,
                          int64_t old_count,
                          int64_t new_count,
                          int64_t size,
                          int64_t align,
                          bool fill_if_debug) {
  const char* func = "luv_alloc_resize";
  if (old_count < 0 || new_count < 0) {
    rt_fail(func, "negative count");
  }
  if (!old && old_count != 0) {
    rt_fail(func, "null with a count that isn't 0");
  }
#if !LUV_RT_DEBUG
  (void)fill_if_debug;
#endif
  LuvArenaState* arena = luv_context->arena;
  bool is_top = old && rt_arena_is_top(arena, old + old_count * size);
  if (new_count <= old_count) {
    uint8_t* new_end = old + new_count * size;
#if LUV_RT_DEBUG
    if (fill_if_debug) {
      memset(new_end, RT_STALE_FILL, (size_t)((old_count - new_count) * size));
    }
#endif
    // Shrinking gives the dropped bytes back if the block is at the top.
    if (is_top) {
      arena->exact_next = new_end;
      arena->aligned_next = rt_align_up(new_end, 8);
    }
    return old;
  }
  if (is_top) {
    int64_t num_bytes = rt_alloc_size(func, new_count, size);
    rt_arena_bump(func, arena, old + num_bytes);
    arena->exact_next = old + num_bytes;
    return old;
  }
  int64_t num_bytes;
  uint8_t* start = rt_arena_alloc(func, new_count, size, align, &num_bytes);
  arena->exact_next = start + num_bytes;
  if (old_count > 0) {
    memcpy(start, old, (size_t)(old_count * size));
#if LUV_RT_DEBUG
    if (fill_if_debug) {
      memset(old, RT_STALE_FILL, (size_t)(old_count * size));
    }
#endif
  }
  return start;
}
