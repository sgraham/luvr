// The runtime that luv programs call through the prelude's foreign functions.
// It isn't part of the compiler, and neither includes the other's headers.
#pragma once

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
