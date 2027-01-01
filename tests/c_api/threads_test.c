/* Many threads on one queue of each kind: every element arrives once, in its producer's order, with
 * what it points to; timeouts and close end every wait, signals end none. */
#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "support.h"

enum { max_threads = 4, per_producer = 5000 };

typedef struct message {
  uint32_t producer;
  uint32_t sequence;
  uint32_t* note; /* written before the push without any lock: the queue is what publishes it */
} message;

typedef struct worker {
  pthread_t thread;
  mpmc_queue* queue; /* or an end of its own, which it destroys */
  uint32_t id;
  uint32_t received[max_threads]; /* consumers: messages by producer */
} worker;

static uint32_t note_of(const message* m) { return m->producer * 1000003u + m->sequence; }

/* The last holder of a queue frees it, whichever thread that is. */
static void* done(const worker* self) {
  mpmc_destroy(self->queue);
  return NULL;
}

/* All ways to push, by turns. */
static void* produce(void* argument) {
  const worker* self = argument;
  uint32_t next = 0;
  while (next < per_producer) {
    message batch[3];
    uint32_t count = next % 3 == 0 && per_producer - next >= 3 ? 3 : 1;
    for (uint32_t i = 0; i < count; ++i) {
      batch[i] = (message){self->id, next + i, malloc(sizeof(uint32_t))};
      CHECK(batch[i].note != NULL);
      *batch[i].note = note_of(&batch[i]);
    }
    int64_t queued = count == 3 ? mpmc_try_push_n(self->queue, batch, count) : 0;
    CHECK(queued >= 0 || queued == -MPMC_FULL);
    for (uint32_t i = queued > 0 ? (uint32_t)queued : 0; i < count; ++i) {
      mpmc_status status = mpmc_push_for(self->queue, &batch[i], 20 * 1000);
      if (status == MPMC_TIMEOUT) status = mpmc_push(self->queue, &batch[i]);
      CHECK(status == MPMC_OK);
    }
    next += count;
  }
  return done(self);
}

static void receive(worker* self, uint32_t* expected, const message* m) {
  CHECK(m->producer < max_threads);
  CHECK(m->sequence >= expected[m->producer]);
  expected[m->producer] = m->sequence + 1;
  CHECK(*m->note == note_of(m));
  free(m->note);
  ++self->received[m->producer];
}

/* All ways to pop, by turns, until the queue is closed and drained. */
static void* consume(void* argument) {
  worker* self = argument;
  uint32_t expected[max_threads] = {0};
  for (uint32_t turn = 0;; ++turn) {
    message batch[3];
    if (turn % 3 == 0) {
      const int64_t n = mpmc_try_pop_n(self->queue, batch, 3);
      if (n == -MPMC_CLOSED) return done(self);
      CHECK(n > 0 || n == -MPMC_EMPTY);
      for (int64_t i = 0; i < n; ++i) receive(self, expected, &batch[i]);
    } else {
      const mpmc_status status = turn % 3 == 1 ? mpmc_pop(self->queue, batch)
                                               : mpmc_pop_for(self->queue, batch, 20 * 1000);
      if (status == MPMC_CLOSED) return done(self);
      CHECK(status == MPMC_OK || (status == MPMC_TIMEOUT && turn % 3 == 2));
      if (status == MPMC_OK) receive(self, expected, batch);
    }
  }
}

static void start(worker* workers, uint32_t count, mpmc_queue* queue,
                  mpmc_queue* (*open)(mpmc_queue*), void* (*body)(void*)) {
  for (uint32_t i = 0; i < count; ++i) {
    workers[i] = (worker){.queue = open(queue), .id = i};
    CHECK(pthread_create(&workers[i].thread, NULL, body, &workers[i]) == 0);
  }
}
static void join(worker* workers, uint32_t count) {
  for (uint32_t i = 0; i < count; ++i) CHECK(pthread_join(workers[i].thread, NULL) == 0);
}

static void transfer(uint32_t producers, uint32_t consumers, mpmc_options options) {
  options.element_size = sizeof(message);
  if (options.kind != MPMC_KIND_SHARDED) {
    options.flags =
        (producers == 1 ? MPMC_SINGLE_PRODUCER : 0) | (consumers == 1 ? MPMC_SINGLE_CONSUMER : 0);
  }
  mpmc_queue* queue = create(&options);
  worker producing[max_threads], consuming[max_threads];
  start(consuming, consumers, queue, open_consumer, consume);
  start(producing, producers, queue, open_producer, produce);
  join(producing, producers);
  CHECK(mpmc_close(queue) == MPMC_OK);
  if (options.kind % 2) mpmc_destroy(queue); /* the consumers hold it */
  join(consuming, consumers);
  for (uint32_t p = 0; p < producers; ++p) {
    uint32_t received = 0;
    for (uint32_t c = 0; c < consumers; ++c) received += consuming[c].received[p];
    CHECK(received == per_producer);
  }
  if (options.kind % 2) return;
  CHECK(mpmc_size_approx(queue) == 0);
  mpmc_destroy(queue);
}

/* The threads of a bounded queue may share its pointer: ends are for uniform code. */
static mpmc_queue* the_queue_itself(mpmc_queue* queue) { return queue; }

static void* wait_for_close(void* argument) {
  const worker* self = argument;
  uint32_t item = 0;
  CHECK((self->id % 2 ? mpmc_pop(self->queue, &item)
                      : mpmc_pop_for(self->queue, &item, MPMC_FOREVER)) == MPMC_CLOSED);
  return done(self);
}
static void* wait_for_room(void* argument) {
  const worker* self = argument;
  CHECK((self->id % 2 ? mpmc_push(self->queue, &self->id)
                      : mpmc_push_for(self->queue, &self->id, MPMC_FOREVER)) == MPMC_CLOSED);
  return done(self);
}

static uint64_t now_ns(void) {
  struct timespec now;
  CHECK(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
  return (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
}

/* Long enough for the waiters to fall asleep. If they have not, the test only checks less. */
static void let_them_sleep(void) {
  const struct timespec pause = {0, 20 * 1000 * 1000};
  nanosleep(&pause, NULL);
}

static void close_ends_every_wait(uint32_t kind, uint32_t wait) {
  mpmc_options options = kind_of(kind, 1, sizeof(uint32_t), 2);
  options.wait = wait;
  mpmc_queue* empty = create(&options);
  mpmc_queue* full = create(&options);
  for (int shard = 0; shard < 2; ++shard) { /* a sharded queue has two, and each end fills one */
    mpmc_queue* in = open_producer(full);
    while (mpmc_try_push(in, &wait) == MPMC_OK) {
    }
    mpmc_destroy(in);
  }
  worker poppers[max_threads], pushers[max_threads];
  start(poppers, max_threads, empty, open_consumer, wait_for_close);
  start(pushers, max_threads, full, open_producer, wait_for_room);
  let_them_sleep();
  mpmc_queue* closer = open_consumer(empty); /* any end closes, of either side */
  CHECK(mpmc_close(closer) == MPMC_OK);
  mpmc_destroy(closer);
  CHECK(mpmc_close(full) == MPMC_OK);
  mpmc_destroy(empty); /* while they wake up */
  mpmc_destroy(full);
  join(poppers, max_threads);
  join(pushers, max_threads);
}

static void timeouts_are_not_early(uint32_t kind, uint32_t wait) {
  mpmc_options options = kind_of(kind, 1, sizeof(uint32_t), 1);
  options.wait = wait;
  mpmc_queue* queue = create(&options);
  mpmc_queue* in = open_producer(queue);
  mpmc_queue* out = open_consumer(queue);
  uint32_t item = 0;
  const uint64_t timeout = 3 * 1000 * 1000;
  uint64_t begin = now_ns();
  CHECK(mpmc_pop_for(out, &item, timeout) == MPMC_TIMEOUT);
  CHECK(now_ns() - begin >= timeout);
  CHECK(mpmc_push(in, &item) == MPMC_OK);
  begin = now_ns();
  CHECK(mpmc_push_for(in, &item, timeout) == MPMC_TIMEOUT);
  CHECK(now_ns() - begin >= timeout);
  mpmc_destroy(in);
  mpmc_destroy(out);
  mpmc_destroy(queue);
}

static void on_signal(int number) { (void)number; }

static void* wait_through_signals(void* argument) {
  const worker* self = argument;
  uint32_t item = 0;
  CHECK(mpmc_pop(self->queue, &item) == MPMC_OK);
  CHECK(item == 42);
  return NULL;
}

static void signals_end_no_wait(void) {
  struct sigaction action;
  memset(&action, 0, sizeof action);
  action.sa_handler = on_signal; /* no SA_RESTART: system calls return EINTR */
  CHECK(sigaction(SIGUSR1, &action, NULL) == 0);
  mpmc_options options = options_of(1, sizeof(uint32_t));
  mpmc_queue* queue = create(&options);
  worker waiter;
  start(&waiter, 1, queue, the_queue_itself, wait_through_signals);
  for (int i = 0; i < 5; ++i) {
    let_them_sleep();
    CHECK(pthread_kill(waiter.thread, SIGUSR1) == 0);
  }
  const uint32_t item = 42;
  CHECK(mpmc_push(queue, &item) == MPMC_OK);
  join(&waiter, 1);
  mpmc_destroy(queue);
}

static void a_forked_child_may_destroy(void) {
  mpmc_options options = options_of(4, sizeof(uint32_t));
  mpmc_queue* queue = create(&options);
  uint32_t item = 1;
  CHECK(mpmc_push(queue, &item) == MPMC_OK);
  const pid_t child = fork();
  CHECK(child >= 0);
  if (child == 0) {
    mpmc_destroy(queue);
    _exit(0);
  }
  int status = 1;
  CHECK(waitpid(child, &status, 0) == child);
  CHECK(status == 0);
  CHECK(mpmc_try_pop(queue, &item) == MPMC_OK);
  mpmc_destroy(queue);
}

static mpmc_options shape_of(uint32_t kind, uint64_t capacity, uint32_t wait) {
  mpmc_options options = kind_of(kind, capacity, sizeof(message), 3);
  options.wait = wait;
  return options;
}

int main(void) {
  a_forked_child_may_destroy(); /* while there is one thread */
  for (uint32_t kind = 0; kind < kinds; ++kind) {
    for (uint64_t capacity = 1; capacity <= 64; capacity *= 8) {
      const mpmc_options sleeping = shape_of(kind, capacity, MPMC_WAIT_SLEEP);
      const mpmc_options spinning = shape_of(kind, capacity, MPMC_WAIT_SPIN);
      transfer(4, 4, sleeping);
      transfer(1, 1, sleeping);
      transfer(4, 1, sleeping);
      transfer(1, 4, sleeping);
      transfer(2, 2, spinning);
      transfer(1, 1, spinning);
    }
    for (uint32_t wait = MPMC_WAIT_SLEEP; wait <= MPMC_WAIT_SPIN; ++wait) {
      close_ends_every_wait(kind, wait);
      timeouts_are_not_early(kind, wait);
    }
  }
  signals_end_no_wait();
  return 0;
}
