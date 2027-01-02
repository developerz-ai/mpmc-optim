/* mpmc_push_n, mpmc_pop_n and their timed forms with many threads, on every kind of queue: nothing is
 * lost, doubled or out of its producer's order, and a wait ends with an element, a close or the
 * timeout. */
#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <time.h>

#include "support.h"

enum { max_threads = 4, per_producer = 4000, batch = 50 };

typedef struct message {
  uint32_t producer, sequence;
  uint64_t check; /* a torn element does not add up */
} message;

typedef struct worker {
  pthread_t thread;
  mpmc_queue* end; /* of its own */
  uint32_t id;
  uint32_t received[max_threads]; /* consumers: messages by producer */
  int64_t result;
} worker;

static void start(worker* workers, uint32_t count, mpmc_queue* queue,
                  mpmc_queue* (*open)(mpmc_queue*), void* (*body)(void*)) {
  for (uint32_t i = 0; i < count; ++i) {
    workers[i] = (worker){.end = open(queue), .id = i};
    CHECK(pthread_create(&workers[i].thread, NULL, body, &workers[i]) == 0);
  }
}
static void join(worker* workers, uint32_t count) {
  for (uint32_t i = 0; i < count; ++i) {
    CHECK(pthread_join(workers[i].thread, NULL) == 0);
    mpmc_destroy(workers[i].end);
  }
}

static uint64_t check_of(const message* m) { return m->producer * 1000003u + m->sequence; }

/* Arrays of 1 to `batch` elements, far longer than the queue. Every other one in timed calls, which
 * return in the middle of it. */
static void* produce(void* argument) {
  worker* self = argument;
  uint32_t next = 0;
  for (uint32_t turn = 0; next < per_producer; ++turn) {
    message items[batch];
    uint32_t count = 1 + turn * 7 % batch;
    if (count > per_producer - next) count = per_producer - next;
    for (uint32_t i = 0; i < count; ++i) {
      items[i] = (message){self->id, next + i, 0};
      items[i].check = check_of(&items[i]);
    }
    if (turn % 2 == 0) {
      CHECK(mpmc_push_n(self->end, items, count) == count);
    } else {
      const uint64_t timeout = turn % 4 == 1 ? 0 : 20 * 1000;
      for (uint32_t done = 0; done < count;) {
        const int64_t n = mpmc_push_n_for(self->end, items + done, count - done, timeout);
        CHECK((n > 0 && n <= count - done) || n == -MPMC_TIMEOUT);
        if (n > 0) done += (uint32_t)n;
      }
    }
    next += count;
  }
  return NULL;
}

static void* consume(void* argument) {
  worker* self = argument;
  uint32_t expected[max_threads] = {0};
  for (uint32_t turn = 0;; ++turn) {
    message items[batch];
    const uint32_t most = 1 + turn * 3 % batch;
    const int timed = turn % 2;
    const int64_t n = timed ? mpmc_pop_n_for(self->end, items, most, 20 * 1000)
                            : mpmc_pop_n(self->end, items, most);
    if (n == -MPMC_CLOSED) return NULL;
    CHECK((n > 0 && n <= most) || (timed && n == -MPMC_TIMEOUT));
    for (int64_t i = 0; i < n; ++i) {
      const message* m = &items[i];
      CHECK(m->producer < max_threads && m->check == check_of(m));
      CHECK(m->sequence >= expected[m->producer]);
      expected[m->producer] = m->sequence + 1;
      ++self->received[m->producer];
    }
  }
}

static void transfer(uint32_t kind, uint64_t capacity, uint32_t wait, uint32_t producers,
                     uint32_t consumers) {
  mpmc_options options = kind_of(kind, capacity, sizeof(message), 2);
  options.wait = wait;
  if (kind != MPMC_KIND_SHARDED) {
    options.flags =
        (producers == 1 ? MPMC_SINGLE_PRODUCER : 0) | (consumers == 1 ? MPMC_SINGLE_CONSUMER : 0);
  }
  mpmc_queue* queue = create(&options);
  worker producing[max_threads], consuming[max_threads];
  start(consuming, consumers, queue, open_consumer, consume);
  start(producing, producers, queue, open_producer, produce);
  join(producing, producers);
  CHECK(mpmc_close(queue) == MPMC_OK);
  join(consuming, consumers);
  for (uint32_t p = 0; p < producers; ++p) {
    uint32_t received = 0;
    for (uint32_t c = 0; c < consumers; ++c) received += consuming[c].received[p];
    CHECK(received == per_producer); /* in order and none doubled: so none is missing */
  }
  CHECK(mpmc_size_approx(queue) == 0);
  mpmc_destroy(queue);
}

/* Long enough for the waiters to fall asleep. If they have not, the test only checks less. */
static void let_them_sleep(void) {
  const struct timespec pause = {0, 10 * 1000 * 1000};
  nanosleep(&pause, NULL);
}

static void* push_until_closed(void* argument) {
  worker* self = argument;
  const uint32_t items[batch] = {0};
  self->result = self->id % 2 ? mpmc_push_n(self->end, items, batch)
                              : mpmc_push_n_for(self->end, items, batch, MPMC_FOREVER);
  return NULL;
}
static void* pop_until_closed(void* argument) {
  worker* self = argument;
  uint32_t items[batch];
  self->result = self->id % 2 ? mpmc_pop_n(self->end, items, batch)
                              : mpmc_pop_n_for(self->end, items, batch, MPMC_FOREVER);
  return NULL;
}

/* A push that waits with a part of its array in the queue reports that part, and consumers get exactly
 * the elements that were reported. One that got nothing in says CLOSED. */
static void close_ends_every_wait(uint32_t kind, uint32_t wait) {
  mpmc_options options = kind_of(kind, 2, sizeof(uint32_t), 2);
  options.wait = wait;
  mpmc_queue* full = create(&options);
  mpmc_queue* empty = create(&options);
  worker pushers[max_threads], poppers[max_threads];
  start(pushers, max_threads, full, open_producer, push_until_closed);
  start(poppers, max_threads, empty, open_consumer, pop_until_closed);
  let_them_sleep();
  CHECK(mpmc_close(full) == MPMC_OK && mpmc_close(empty) == MPMC_OK);
  join(pushers, max_threads);
  join(poppers, max_threads);

  int64_t pushed = 0;
  for (int i = 0; i < max_threads; ++i) {
    CHECK(poppers[i].result == -MPMC_CLOSED);
    const int64_t n = pushers[i].result;
    CHECK((n > 0 && n < batch) || n == -MPMC_CLOSED);
    if (n > 0) pushed += n;
  }
  CHECK(pushed <= (int64_t)mpmc_capacity(full));
  mpmc_queue* out = open_consumer(full);
  uint32_t items[batch];
  for (int64_t n; (n = mpmc_pop_n(out, items, batch)) != -MPMC_CLOSED; pushed -= n) CHECK(n > 0);
  CHECK(pushed == 0);
  mpmc_destroy(out);
  mpmc_destroy(full);
  mpmc_destroy(empty);
}

static uint64_t now_ns(void) {
  struct timespec now;
  CHECK(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
  return (uint64_t)now.tv_sec * 1000000000u + (uint64_t)now.tv_nsec;
}

static void timeouts_are_not_early(uint32_t kind, uint32_t wait) {
  mpmc_options options = kind_of(kind, 2, sizeof(uint32_t), 1);
  options.wait = wait;
  mpmc_queue* queue = create(&options);
  mpmc_queue* in = open_producer(queue);
  mpmc_queue* out = open_consumer(queue);
  uint32_t items[3] = {0};
  const uint64_t timeout = 3 * 1000 * 1000;
  uint64_t begin = now_ns();
  CHECK(mpmc_pop_n_for(out, items, 3, timeout) == -MPMC_TIMEOUT);
  CHECK(now_ns() - begin >= timeout);
  begin = now_ns();
  CHECK(mpmc_push_n_for(in, items, 3, timeout) == 2); /* it waited for room for the third */
  CHECK(now_ns() - begin >= timeout);
  begin = now_ns();
  CHECK(mpmc_push_n_for(in, items, 3, timeout) == -MPMC_TIMEOUT);
  CHECK(now_ns() - begin >= timeout);
  mpmc_destroy(in);
  mpmc_destroy(out);
  mpmc_destroy(queue);
}

/* Makes room for one element every millisecond, so that no single wait is long. */
static void* drain_slowly(void* argument) {
  worker* self = argument;
  const struct timespec pause = {0, 1000 * 1000};
  uint32_t item;
  while (mpmc_pop(self->end, &item) == MPMC_OK) {
    if (!mpmc_is_closed(self->end)) nanosleep(&pause, NULL);
  }
  return NULL;
}

/* The waits of a call have one timeout together. With one each, this push would get all of its
 * elements in. */
static void many_waits_share_a_timeout(uint32_t wait) {
  enum { many = 2000 };
  static const uint32_t items[many];
  mpmc_options options = options_of(1, sizeof(uint32_t));
  options.wait = wait;
  mpmc_queue* queue = create(&options);
  worker consumer;
  start(&consumer, 1, queue, open_consumer, drain_slowly);
  const int64_t pushed = mpmc_push_n_for(queue, items, many, 50 * 1000 * 1000);
  CHECK(pushed > 0 && pushed < many);
  CHECK(mpmc_close(queue) == MPMC_OK);
  join(&consumer, 1);
  mpmc_destroy(queue);
}

int main(void) {
  for (uint32_t kind = 0; kind < kinds; ++kind) {
    for (uint32_t wait = MPMC_WAIT_SLEEP; wait <= MPMC_WAIT_SPIN; ++wait) {
      for (uint64_t capacity = 1; capacity <= 16; capacity *= 4) {
        transfer(kind, capacity, wait, 1, 1);
        transfer(kind, capacity, wait, 2, 2);
        if (wait == MPMC_WAIT_SPIN) continue; /* more threads than cores would only spin */
        transfer(kind, capacity, wait, 4, 2);
        transfer(kind, capacity, wait, 2, 4);
      }
      close_ends_every_wait(kind, wait);
      timeouts_are_not_early(kind, wait);
    }
  }
  many_waits_share_a_timeout(MPMC_WAIT_SLEEP);
  many_waits_share_a_timeout(MPMC_WAIT_SPIN);
  return 0;
}
