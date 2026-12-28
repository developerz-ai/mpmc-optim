/* Links the C library, built without exceptions, in front of C++ code that needs them: the linker
 * must not hand that code the library's aborting constructors. */
#include <mpmc/mpmc.h>

int zero_capacity_throws(void);

int main(void) {
  mpmc_options options = MPMC_OPTIONS_INIT;
  options.capacity = 1;
  options.element_size = 1;
  mpmc_queue* queue;
  if (mpmc_create(&options, &queue) != MPMC_OK) return 1;
  mpmc_destroy(queue);
  return zero_capacity_throws() ? 0 : 2;
}
