/* One element through the queue, then close and drain. */
#include <mpmc/mpmc.h>

#include <stdint.h>
#include <stdio.h>

int main(void) {
  mpmc_options options = MPMC_OPTIONS_INIT;
  options.capacity = 8;
  options.element_size = sizeof(uint64_t);

  mpmc_queue* queue = NULL;
  if (mpmc_create(&options, &queue) != MPMC_OK) return 1;
  const uint64_t in = 42;
  uint64_t out = 0;
  int ok = mpmc_push(queue, &in) == MPMC_OK && mpmc_close(queue) == MPMC_OK;
  ok = ok && mpmc_pop(queue, &out) == MPMC_OK && out == in;
  ok = ok && mpmc_pop(queue, &out) == MPMC_CLOSED;
  mpmc_destroy(queue);
  if (!ok) puts("mpmc C consumer smoke test failed");
  return ok ? 0 : 1;
}
