/* What a thread that stops inside a push costs the others, which is where the kinds differ most: a
 * signal handler holds a pushing thread wherever it happens to be, and this thread goes on alone.
 *
 * The answers are exact for each place the thread can stop at, so a failure is a bug, never bad luck.
 * Luck is in how many of the rounds stop between claim and publish: with elements of 1024 bytes, most
 * of them. A bounded queue in place of the lock-free one fails in the first few. */
#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <string.h>

#include "support.h"

enum { slots = 8, rounds = 2000 };

typedef struct element {
  uint64_t words[128];
} element;

static atomic_uint stopped; /* the round in which the pusher stands still */
static atomic_uint resumed; /* the last round that it may leave */
static atomic_bool finish;

static void stand_still(int number) {
  (void)number;
  const unsigned round = atomic_load(&stopped) + 1;
  atomic_store(&stopped, round);
  while (atomic_load(&resumed) != round) {
  }
}

static void* push_for_ever(void* end) {
  static const element zero;
  while (!atomic_load(&finish)) (void)mpmc_try_push(end, &zero);
  return NULL;
}

static void a_stopped_push_holds_up_nobody(uint32_t kind) {
  atomic_store(&stopped, 0);
  atomic_store(&resumed, 0);
  atomic_store(&finish, false);
  const mpmc_options options = kind_of(kind, slots, sizeof(element), 2);
  mpmc_queue* queue = create(&options);
  mpmc_queue* theirs = open_producer(queue); /* shard 0 of a sharded queue */
  mpmc_queue* ours = open_producer(queue);   /* shard 1 */
  mpmc_queue* out = open_consumer(queue);
  pthread_t pusher;
  CHECK(pthread_create(&pusher, NULL, push_for_ever, theirs) == 0);

  static element item, got;
  for (unsigned round = 1; round <= rounds; ++round) {
    CHECK(pthread_kill(pusher, SIGUSR1) == 0);
    while (atomic_load(&stopped) != round) {
    }
    while (mpmc_try_pop(out, &got) == MPMC_OK) {
    }
    for (int i = 0; i < 3 * slots; ++i) { /* laps enough to come by the stopped thread's slot */
      ++item.words[0];
      CHECK(mpmc_try_push(ours, &item) == MPMC_OK);
      CHECK(mpmc_try_pop(out, &got) == MPMC_OK);
      CHECK(got.words[0] == item.words[0]);
    }
    atomic_store(&resumed, round);
  }

  atomic_store(&finish, true);
  CHECK(pthread_join(pusher, NULL) == 0);
  mpmc_destroy(theirs);
  mpmc_destroy(ours);
  mpmc_destroy(out);
  mpmc_destroy(queue);
}

int main(void) {
  struct sigaction action;
  memset(&action, 0, sizeof action);
  action.sa_handler = stand_still;
  CHECK(sigaction(SIGUSR1, &action, NULL) == 0);
  a_stopped_push_holds_up_nobody(MPMC_KIND_LOCK_FREE);
  a_stopped_push_holds_up_nobody(MPMC_KIND_SHARDED); /* but for its own shard */
  return 0;
}
