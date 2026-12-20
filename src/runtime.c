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
}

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

void luv_arena_release(LuvArenaState* arena) {
  RtFreeArena* released = (RtFreeArena*)(arena->base + sizeof(LuvArenaState));
  released->next = rt_free_arenas;
  released->end = arena->end;
  rt_free_arenas = released;
}
