// The C main for a program that's linked from a luv object.

#include "runtime.h"

// The program's main. Its result, which is a luv int, is the exit status.
int64_t luv_main(void);

int main(void) {
  luv_context_init();
  return (int)luv_main();
}
