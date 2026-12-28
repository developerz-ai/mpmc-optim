#include <mpmc/mpmc.h>

int main(void) {
  mpmc_options options = MPMC_OPTIONS_INIT;
  options.capacity = 8;
  options.element_size = sizeof(int);
  mpmc_queue* queue;
  if (mpmc_create(&options, &queue) != MPMC_OK) return 1;

  const int in = 1;
  int out = 0;
  const int ok = mpmc_push(queue, &in) == MPMC_OK && mpmc_pop(queue, &out) == MPMC_OK && out == in;
  mpmc_destroy(queue);
  return ok ? 0 : 1;
}
