// mmap()'s flags are only declared with -std=c11 if this is defined.
#if defined(__linux__)
#define _DEFAULT_SOURCE
#endif

#include "runtime.h"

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

// Every failure in the runtime ends here.
static RT_NORETURN void rt_fail(const char* msg) {
  rt_write_stderr("luv: ");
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
    rt_fail("Out of address space.");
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
    rt_fail("Out of memory.");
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
static void rt_check_live(LuvArenaState* arena, const char* msg) {
  if (arena->base != (uint8_t*)arena) {
    rt_fail(msg);
  }
}
#endif

void luv_arena_release(LuvArenaState* arena) {
  uint8_t* base = arena->base;
  uint8_t* end = arena->end;
#if LUV_RT_DEBUG
  rt_check_live(arena, "luv_arena_release: the arena is released");
#endif
  if (arena == luv_context->scratch[0] || arena == luv_context->scratch[1]) {
    rt_fail("luv_arena_release: the arena is a scratch arena");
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
