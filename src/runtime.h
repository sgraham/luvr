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
// range keeps what it had committed.
void luv_arena_release(LuvArenaState* arena);
