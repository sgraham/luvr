// The C main for a program that's linked from a luv object.

#include "runtime.h"

// The program's main. Its result, which is a luv int, is the exit status.
int64_t luv_main(void);

int main(int argc, char** argv) {
  luv_context_init();
  luv_args_init(argc - 1, argv + 1);
  return (int)luv_main();
}
