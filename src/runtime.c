// mmap()'s flags are only declared with -std=c11 if this is defined.
#if defined(__linux__)
#define _DEFAULT_SOURCE
#endif

#include "runtime.h"

#include "float_str.h"

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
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
static_assert(offsetof(LuvDictTable, count) == 0, "_DictTable._count");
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

#if defined(_WIN32)
typedef DWORD RtStream;
#define RT_STDOUT STD_OUTPUT_HANDLE
#define RT_STDERR STD_ERROR_HANDLE
#else
typedef int RtStream;
#define RT_STDOUT 1
#define RT_STDERR 2
#endif

// Writes all len bytes at data, or as many as can be written. Nothing can be
// done about a failed write, so it isn't reported.
static void rt_write(RtStream stream, const uint8_t* data, int64_t len) {
#if defined(_WIN32)
  HANDLE handle = GetStdHandle(stream);
  while (len > 0) {
    // WriteFile takes a 32-bit count.
    DWORD chunk = len > UINT32_MAX ? UINT32_MAX : (DWORD)len;
    DWORD written;
    if (!WriteFile(handle, data, chunk, &written, NULL)) {
      return;
    }
    data += written;
    len -= written;
  }
#else
  while (len > 0) {
    ssize_t written = write(stream, data, (size_t)len);
    if (written < 0) {
      if (errno == EINTR) {
        continue;
      }
      return;
    }
    data += written;
    len -= written;
  }
#endif
}

static void rt_write_stderr(const char* s) {
  rt_write(RT_STDERR, (const uint8_t*)s, (int64_t)strlen(s));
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

void luv_write_stdout(uint8_t* data, int64_t len) {
  rt_write(RT_STDOUT, data, len);
}

void luv_write_stderr(uint8_t* data, int64_t len) {
  rt_write(RT_STDERR, data, len);
}

#if defined(_WIN32)
typedef HANDLE RtFile;
#define RT_NO_FILE INVALID_HANDLE_VALUE
#else
typedef int RtFile;
#define RT_NO_FILE (-1)
#endif

static RtFile rt_open(const char* path) {
#if defined(_WIN32)
  return CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                     FILE_ATTRIBUTE_NORMAL, NULL);
#else
  return open(path, O_RDONLY);
#endif
}

static void rt_close(RtFile file) {
#if defined(_WIN32)
  CloseHandle(file);
#else
  close(file);
#endif
}

// Returns the size of a regular file, or -1 if it isn't one.
static int64_t rt_file_size(RtFile file) {
#if defined(_WIN32)
  LARGE_INTEGER size;
  return GetFileType(file) == FILE_TYPE_DISK && GetFileSizeEx(file, &size) ? size.QuadPart : -1;
#else
  struct stat info;
  return fstat(file, &info) == 0 && S_ISREG(info.st_mode) ? info.st_size : -1;
#endif
}

// Reads up to len bytes to dst. Returns how many were read, which is 0 at the
// end of the file, or -1 if it failed.
static int64_t rt_read(RtFile file, uint8_t* dst, int64_t len) {
#if defined(_WIN32)
  // ReadFile takes a 32-bit count.
  DWORD chunk = len > UINT32_MAX ? UINT32_MAX : (DWORD)len;
  DWORD num_read;
  return ReadFile(file, dst, chunk, &num_read, NULL) ? (int64_t)num_read : -1;
#else
  for (;;) {
    ssize_t num_read = read(file, dst, (size_t)len);
    if (num_read >= 0 || errno != EINTR) {
      return num_read;
    }
  }
#endif
}

uint8_t* luv_read_file(uint8_t* path, int64_t path_len, int64_t* len) {
  int64_t num_bytes;
  char* c_path = (char*)rt_arena_alloc("luv_read_file", path_len + 1, 1, 1, &num_bytes);
  memcpy(c_path, path, (size_t)path_len);
  c_path[path_len] = 0;

  RtFile file = rt_open(c_path);
  if (file == RT_NO_FILE) {
    return NULL;
  }
  uint8_t* contents = NULL;
  int64_t size = rt_file_size(file);
  if (size >= 0) {
    contents = rt_arena_alloc("luv_read_file", size, 1, 1, &num_bytes);
    int64_t pos = 0;
    while (pos < size) {
      int64_t num_read = rt_read(file, contents + pos, size - pos);
      if (num_read <= 0) {
        break;
      }
      pos += num_read;
    }
    if (pos < size) {
      contents = NULL;
    }
    *len = size;
  }
  rt_close(file);
  return contents;
}

static int rt_num_args;
static char** rt_args;

void luv_args_init(int num_args, char** args) {
  rt_num_args = num_args;
  rt_args = args;
}

int64_t luv_num_args(void) {
  return rt_num_args;
}

uint8_t* luv_arg(int64_t i, int64_t* len) {
  *len = (int64_t)strlen(rt_args[i]);
  return (uint8_t*)rt_args[i];
}

void luv_exit(int64_t status) {
  exit((int)status);
}

// Writes v's digits in base 10 or 16, and returns how many there are.
static int64_t rt_format_digits(uint8_t* dst, uint64_t v, uint64_t base) {
  uint8_t digits[20];
  int64_t len = 0;
  for (;;) {
    digits[len++] = (uint8_t) "0123456789abcdef"[v % base];
    v /= base;
    if (v == 0) {
      break;
    }
  }
  for (int64_t i = 0; i < len; ++i) {
    dst[i] = digits[len - 1 - i];
  }
  return len;
}

int64_t luv_format_i64(uint8_t* dst, int64_t v) {
  if (v >= 0) {
    return rt_format_digits(dst, (uint64_t)v, 10);
  }
  dst[0] = '-';
  // Negating in uint64_t is defined for INT64_MIN.
  return 1 + rt_format_digits(dst + 1, 0 - (uint64_t)v, 10);
}

int64_t luv_format_u64(uint8_t* dst, uint64_t v) {
  return rt_format_digits(dst, v, 10);
}

static int64_t rt_format_text(uint8_t* dst, const char* text) {
  size_t len = strlen(text);
  memcpy(dst, text, len);
  return (int64_t)len;
}

int64_t luv_format_bool(uint8_t* dst, bool v) {
  return rt_format_text(dst, v ? "true" : "false");
}

int64_t luv_format_ptr(uint8_t* dst, uint8_t* v) {
  if (!v) {
    return rt_format_text(dst, "null");
  }
  dst[0] = '0';
  dst[1] = 'x';
  return 2 + rt_format_digits(dst + 2, (uint64_t)(uintptr_t)v, 16);
}

// Returns the length of the valid UTF-8 sequence of one code point at s, which
// has len bytes, and sets *out to its code point. Returns 0 if there isn't one,
// which includes overlong forms, surrogates, and values past 0x10FFFF.
static int64_t rt_utf8_decode(const uint8_t* s, int64_t len, uint32_t* out) {
  uint32_t c = s[0];
  if (c < 0x80) {
    *out = c;
    return 1;
  }
  int64_t n;
  uint32_t lowest;
  if (c >= 0xC0 && c < 0xE0) {
    n = 2;
    c &= 0x1F;
    lowest = 0x80;
  } else if (c >= 0xE0 && c < 0xF0) {
    n = 3;
    c &= 0x0F;
    lowest = 0x800;
  } else if (c >= 0xF0 && c < 0xF8) {
    n = 4;
    c &= 0x07;
    lowest = 0x10000;
  } else {
    return 0;
  }
  if (n > len) {
    return 0;
  }
  for (int64_t k = 1; k < n; ++k) {
    if ((s[k] & 0xC0) != 0x80) {
      return 0;
    }
    c = c << 6 | (s[k] & 0x3F);
  }
  if (c < lowest || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) {
    return 0;
  }
  *out = c;
  return n;
}

static int64_t rt_format_hex_escape(uint8_t* dst, uint8_t c) {
  dst[0] = '\\';
  dst[1] = 'x';
  dst[2] = (uint8_t) "0123456789abcdef"[c >> 4];
  dst[3] = (uint8_t) "0123456789abcdef"[c & 15];
  return 4;
}

// Writes the character at s, which has len bytes, as it's written in a literal
// quoted by quote, and sets *used to its length in bytes. Control characters
// and invalid UTF-8 are escaped, and so is '$' in a str, where it would start
// an interpolation. Returns the length of what's written, which is at most 4
// bytes for each byte of s that's used.
static int64_t rt_format_quoted_char(uint8_t* dst,
                                     const uint8_t* s,
                                     int64_t len,
                                     uint8_t quote,
                                     int64_t* used) {
  uint8_t c = s[0];
  *used = 1;
  const char* named = NULL;
  switch (c) {
    case '\\':
      named = "\\\\";
      break;
    case '\n':
      named = "\\n";
      break;
    case '\t':
      named = "\\t";
      break;
    case '\r':
      named = "\\r";
      break;
    default:
      break;
  }
  if (c == quote || (c == '$' && quote == '"')) {
    dst[0] = '\\';
    dst[1] = c;
    return 2;
  }
  if (named) {
    return rt_format_text(dst, named);
  }
  if (c < 0x20 || c == 0x7F) {
    return rt_format_hex_escape(dst, c);
  }
  if (c < 0x80) {
    dst[0] = c;
    return 1;
  }
  uint32_t cp;
  int64_t n = rt_utf8_decode(s, len, &cp);
  if (n == 0) {
    return rt_format_hex_escape(dst, c);
  }
  *used = n;
  // U+0080 to U+009F are control characters too, which are valid UTF-8 but
  // print as nothing or as garbage.
  if (cp < 0xA0) {
    int64_t out = rt_format_text(dst, "\\u{");
    out += rt_format_digits(dst + out, cp, 16);
    dst[out++] = '}';
    return out;
  }
  memcpy(dst, s, (size_t)n);
  return n;
}

int64_t luv_format_quoted(uint8_t* dst, uint8_t* src, int64_t len) {
  int64_t out = 0;
  dst[out++] = '"';
  for (int64_t i = 0; i < len;) {
    int64_t used;
    out += rt_format_quoted_char(dst + out, src + i, len - i, '"', &used);
    i += used;
  }
  dst[out++] = '"';
  return out;
}

// Returns the length of c's UTF-8 encoding, which is written to dst. c is a
// Unicode scalar value.
static int64_t rt_utf8_encode(uint8_t* dst, uint32_t c) {
  if (c < 0x80) {
    dst[0] = (uint8_t)c;
    return 1;
  }
  if (c < 0x800) {
    dst[0] = (uint8_t)(0xC0 | c >> 6);
    dst[1] = (uint8_t)(0x80 | (c & 0x3F));
    return 2;
  }
  if (c < 0x10000) {
    dst[0] = (uint8_t)(0xE0 | c >> 12);
    dst[1] = (uint8_t)(0x80 | (c >> 6 & 0x3F));
    dst[2] = (uint8_t)(0x80 | (c & 0x3F));
    return 3;
  }
  dst[0] = (uint8_t)(0xF0 | c >> 18);
  dst[1] = (uint8_t)(0x80 | (c >> 12 & 0x3F));
  dst[2] = (uint8_t)(0x80 | (c >> 6 & 0x3F));
  dst[3] = (uint8_t)(0x80 | (c & 0x3F));
  return 4;
}

int64_t luv_format_quoted_codepoint(uint8_t* dst, uint32_t c) {
  // A value that isn't a Unicode scalar value is written as U+FFFD, as it's
  // printed.
  if (c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF)) {
    c = 0xFFFD;
  }
  uint8_t encoded[4];
  int64_t len = rt_utf8_encode(encoded, c);
  int64_t out = 0;
  dst[out++] = '\'';
  int64_t used;
  out += rt_format_quoted_char(dst + out, encoded, len, '\'', &used);
  dst[out++] = '\'';
  return out;
}

#define RT_DICT_FIRST_SEGMENT 64
#define RT_DICT_INDEX_SLOTS 16

static uint32_t* rt_dict_index(LuvDictTable* t) {
  return (uint32_t*)(t + 1);
}

// Returns the segment that entry n is in, which is log2((n >> 6) + 1).
static int rt_dict_segment(int64_t n) {
  uint64_t v = (uint64_t)(n >> 6) + 1;
  int s = 0;
  while (v >>= 1) {
    ++s;
  }
  return s;
}

// Returns the number of the first entry in segment s.
static int64_t rt_dict_segment_first(int s) {
  return ((int64_t)RT_DICT_FIRST_SEGMENT << s) - RT_DICT_FIRST_SEGMENT;
}

// Returns entry n of the table, whose entries are size bytes each.
static uint8_t* rt_dict_entry(LuvDictTable* t, int64_t n, int64_t size) {
  int s = rt_dict_segment(n);
  return t->segments[s] + (n - rt_dict_segment_first(s)) * size;
}

uint8_t* luv_dict_find(LuvDictTable* t, uint64_t hash, int64_t* cursor, int64_t entry_size) {
  if (!t) {
    return NULL;
  }
  for (int64_t probed = *cursor;;) {
    uint32_t slot = rt_dict_index(t)[(hash + (uint64_t)probed) & (uint64_t)t->mask];
    if (slot == 0) {
      return NULL;
    }
    ++probed;
    uint8_t* entry = rt_dict_entry(t, slot - 1, entry_size);
    if (*(uint64_t*)entry == hash) {
      *cursor = probed;
      return entry;
    }
  }
}

// Returns zeroed space for num_bytes bytes in the current arena.
static uint8_t* rt_dict_alloc_zeroed(int64_t num_bytes, int64_t align) {
  int64_t allocated;
  uint8_t* mem = rt_arena_alloc("luv_dict_insert", num_bytes, 1, align, &allocated);
  memset(mem, 0, (size_t)allocated);
  return mem;
}

// Returns a new table with slots index slots, which are all empty.
static LuvDictTable* rt_dict_alloc_table(int64_t slots) {
  LuvDictTable* t = (LuvDictTable*)rt_dict_alloc_zeroed(
      (int64_t)sizeof(LuvDictTable) + slots * (int64_t)sizeof(uint32_t), 8);
  t->mask = slots - 1;
  return t;
}

// Puts entry n, whose hash is hash, in the first empty slot at or after slot
// hash & mask, wrapping around.
static void rt_dict_index_add(LuvDictTable* t, uint64_t hash, int64_t n) {
  uint32_t* index = rt_dict_index(t);
  uint64_t i = hash & (uint64_t)t->mask;
  while (index[i] != 0) {
    i = (i + 1) & (uint64_t)t->mask;
  }
  index[i] = (uint32_t)(n + 1);
}

// Returns a copy of the table with twice as many index slots, refilled from the
// hashes stored in the entries, which don't move.
static LuvDictTable* rt_dict_grow(LuvDictTable* t, int64_t entry_size) {
  LuvDictTable* grown = rt_dict_alloc_table(2 * (t->mask + 1));
  grown->count = t->count;
  memcpy(grown->segments, t->segments, sizeof(t->segments));
  for (int64_t n = 0; n < t->count; ++n) {
    rt_dict_index_add(grown, *(uint64_t*)rt_dict_entry(grown, n, entry_size), n);
  }
#if LUV_RT_DEBUG
  memset(t, RT_STALE_FILL, sizeof(LuvDictTable) + (size_t)(t->mask + 1) * sizeof(uint32_t));
#endif
  return grown;
}

uint8_t* luv_dict_insert(LuvDictTable** table,
                         uint64_t hash,
                         int64_t entry_size,
                         int64_t entry_align) {
  LuvDictTable* t = *table;
  if (!t) {
    t = rt_dict_alloc_table(RT_DICT_INDEX_SLOTS);
  }
  int64_t count = t->count;
  int s = rt_dict_segment(count);
  if (count == rt_dict_segment_first(s)) {
    int64_t num_bytes =
        rt_alloc_size("luv_dict_insert", (int64_t)RT_DICT_FIRST_SEGMENT << s, entry_size);
    t->segments[s] = rt_dict_alloc_zeroed(num_bytes, entry_align);
  }
  uint8_t* entry = rt_dict_entry(t, count, entry_size);
  *(uint64_t*)entry = hash;
  rt_dict_index_add(t, hash, count);
  t->count = count + 1;
  if (3 * t->count > 2 * (t->mask + 1)) {
    t = rt_dict_grow(t, entry_size);
  }
  *table = t;
  return entry;
}

uint8_t* luv_dict_next(LuvDictTable* t, int64_t* cursor, int64_t entry_size) {
  if (!t || *cursor == t->count) {
    return NULL;
  }
  return rt_dict_entry(t, (*cursor)++, entry_size);
}

int64_t luv_format_f64(uint8_t* dst, double v) {
  char buf[FLOAT_STR_MAX];
  float_as_str_precise_slow(buf, v, /*is_f32=*/false);
  return rt_format_text(dst, buf);
}

int64_t luv_format_f32(uint8_t* dst, float v) {
  char buf[FLOAT_STR_MAX];
  float_as_str_precise_slow(buf, v, /*is_f32=*/true);
  return rt_format_text(dst, buf);
}
