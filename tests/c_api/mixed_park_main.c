/* The C library, which parks on the system's own primitive, in one program with C++ code built
 * with MPMC_PARK_PORTABLE. Each side has a sleeper that only its own kind of wake reaches: a
 * linker that merged the two parking implementations would leave one of them asleep. */
#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <time.h>

#include "support.h"

int portable_sleeper_wakes(void);

static void* sleeper(void* queue) {
  static int value;
  return mpmc_pop(queue, &value) == MPMC_OK ? &value : NULL;
}

int main(void) {
  mpmc_options options = options_of(1, sizeof(int));
  mpmc_queue* queue = create(&options);
  pthread_t thread;
  CHECK(pthread_create(&thread, NULL, sleeper, queue) == 0);
  /* Long enough for the sleeper to be asleep. Not synchronisation: without it the test passes
   * all the same, and only proves less. */
  const struct timespec nap = {0, 100 * 1000 * 1000};
  nanosleep(&nap, NULL);
  const int sent = 7;
  CHECK(mpmc_push(queue, &sent) == MPMC_OK);
  void* received = NULL;
  CHECK(pthread_join(thread, &received) ==
        0); /* a lost wake hangs here, until the test's timeout */
  CHECK(received != NULL && *(int*)received == sent);
  mpmc_destroy(queue);

  CHECK(portable_sleeper_wakes());
  return 0;
}
