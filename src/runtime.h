// The runtime that luv programs call through the prelude's foreign functions.
// It isn't part of the compiler, and neither includes the other's headers.
#pragma once

#include <stdbool.h>
#include <stdint.h>

// _ArenaState from prelude. It's stored at the start of the arena, with program
// allocations after it. The fields' order and types have to match the prelude.
typedef struct LuvArenaState {
  // The top, which is always 8-aligned.
  uint8_t* aligned_next;
  // The end of what's committed.
  uint8_t* end;
  // The end of the last block that the runtime allocated or resized.
  uint8_t* exact_next;
  // The start of the range, which is this LuvArenaState.
  uint8_t* base;
  // The end of the range.
  uint8_t* limit;
} LuvArenaState;

// Each arena reserves this much address space.
#define LUV_ARENA_RESERVE ((uint64_t)64 << 30)

// Arenas are committed in steps of this size.
#define LUV_ARENA_COMMIT ((uint64_t)64 << 10)

// Returns a new arena, in a range of addresses that isn't in use.
LuvArenaState* luv_arena_new(void);

// Gives the arena's range back, to be reused by a later luv_arena_new(). The
// range keeps what it had committed. A scratch arena can't be released.
void luv_arena_release(LuvArenaState* arena);

// A thread's luv context. luv code has it in the context register, and the
// runtime's C finds it in luv_context. The current arena has to be at offset 0,
// since that's where emitted code reads and writes it.
typedef struct LuvContext {
  LuvArenaState* arena;
  LuvArenaState* scratch[2];
} LuvContext;

// The context, for the runtime's C. luv has no threads, so there's only one.
extern LuvContext* luv_context;

// Sets up the context with a new current arena and two new scratch arenas, and
// sets luv_context to it. It's called once, before any luv code runs.
LuvContext* luv_context_init(void);

// Returns the context's scratch arena that isn't current.
LuvArenaState* luv_scratch_arena(void);

// Puts the arena's top back to aligned_next and exact_next, which were saved
// from the arena earlier.
void luv_arena_reset_top(LuvArenaState* arena, uint8_t* aligned_next, uint8_t* exact_next);

// Returns space for new_count values of size bytes each, which starts with the
// values that old had, up to the smaller of the two counts. The result is old
// when shrinking, or when old is at the top of the current arena, and is a new
// block in the current arena with the given alignment otherwise. Shrinking a
// block at the top gives the dropped bytes back. If fill_if_debug is true, a
// debug runtime fills what's left behind. old can be null if old_count is 0.
uint8_t* luv_alloc_resize(uint8_t* old,
                          int64_t old_count,
                          int64_t new_count,
                          int64_t size,
                          int64_t align,
                          bool fill_if_debug);

// Writes the len bytes at data to stdout.
void luv_write_stdout(uint8_t* data, int64_t len);

// Writes the len bytes at data to stderr.
void luv_write_stderr(uint8_t* data, int64_t len);

// Returns the contents of the regular file at path in the current arena, and
// sets *len to its length, or returns null if it can't be read. The result
// isn't null for an empty file.
uint8_t* luv_read_file(uint8_t* path, int64_t path_len, int64_t* len);

// Sets the arguments that luv_num_args and luv_arg return, which don't include
// the program's name. args isn't copied.
void luv_args_init(int num_args, char** args);

int64_t luv_num_args(void);

// Returns argument i, and sets *len to its length.
uint8_t* luv_arg(int64_t i, int64_t* len);

// Ends the program with an exit status.
void luv_exit(int64_t status);

// The luv_format_* functions write a value's text to dst, and return its
// length, which is at most 64 bytes.
int64_t luv_format_i64(uint8_t* dst, int64_t v);
int64_t luv_format_u64(uint8_t* dst, uint64_t v);
int64_t luv_format_bool(uint8_t* dst, bool v);
// A float is written as Python's repr() writes it, with an f32's digits the
// shortest that read back as the f32.
int64_t luv_format_f64(uint8_t* dst, double v);
int64_t luv_format_f32(uint8_t* dst, float v);
// A pointer is written as null, or in hex with a 0x prefix.
int64_t luv_format_ptr(uint8_t* dst, uint8_t* v);

// Writes the len bytes at src as a quoted and escaped luv string literal.
// Control characters and invalid UTF-8 are escaped. The length is at most 4
// bytes for each byte of src, plus 2.
int64_t luv_format_quoted(uint8_t* dst, uint8_t* src, int64_t len);
// Writes c as a quoted and escaped luv codepoint literal. The length is at most
// 12 bytes.
int64_t luv_format_quoted_codepoint(uint8_t* dst, uint32_t c);

// A dict's table, which starts with the prelude's _DictTable.
//
// Entries never move once they're added. Dict's $[] returns a pointer to an
// entry's value, and in d[a] = d[b], the pointer for d[a] is computed before
// d[b] is evaluated, which may insert. If inserting could move entries, d[a]'s
// pointer would be left pointing at the old storage. So entries are in
// segments that are never moved or freed: entry n is in segment
// s = log2((n >> 6) + 1), which holds 64 << s entries. Growing allocates the
// next segment, and 26 segments hold more entries than a u32 entry number
// can count.
//
// Lookups go through the index, which follows the segments and is mask + 1
// slots, probed linearly. A slot holds 0 if it's empty, or an entry number
// plus 1. Entries start with their hash, so a larger index is filled from the
// stored hashes without hashing any key again, and without moving any entry.
// The table with the old index is left in its arena.
typedef struct LuvDictTable {
  int64_t count;
  int64_t mask;
  uint8_t* segments[26];
} LuvDictTable;

// Returns the next entry whose hash is hash, or null if there are no more.
// *cursor starts at 0, and is advanced past the entry that's returned.
uint8_t* luv_dict_find(LuvDictTable* t, uint64_t hash, int64_t* cursor, int64_t entry_size);

// Adds a zeroed entry with hash, and returns it. The caller has already found
// that its key isn't in the table. *t is allocated in the current arena if it's
// null, and is replaced by a table with a larger index to keep the index at
// most 2/3 full. Entries never move.
uint8_t* luv_dict_insert(LuvDictTable** t, uint64_t hash, int64_t entry_size, int64_t entry_align);

// Returns entry *cursor and advances *cursor, or returns null after the last
// entry. Entries are in the order they were added.
uint8_t* luv_dict_next(LuvDictTable* t, int64_t* cursor, int64_t entry_size);
