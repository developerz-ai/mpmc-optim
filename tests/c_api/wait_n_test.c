/* mpmc_push_n, mpmc_pop_n and their timed forms on one thread, on every kind of queue: what they move,
 * when they stop, what they report. With threads: wait_n_threads_test.c. */
#include <errno.h>
#include <string.h>

#include "support.h"

enum { slots = 8, parts = 3 };

typedef struct ends {
  mpmc_queue *queue, *in, *out;
} ends;

static ends open_ends(const mpmc_options* options) {
  mpmc_queue* queue = create(options);
  return (ends){queue, open_producer(queue), open_consumer(queue)};
}
/* The queue itself in place of its ends, which a sharded queue does not allow. */
static ends without_ends(const mpmc_options* options) {
  mpmc_queue* queue = create(options);
  return (ends){queue, queue, queue};
}
static void destroy(ends q) {
  if (q.in != q.queue) mpmc_destroy(q.in);
  if (q.out != q.queue) mpmc_destroy(q.out);
  mpmc_destroy(q.queue);
}
/* What one producer can push before it has to wait: a sharded queue gives it one shard. */
static size_t room(const mpmc_options* options) {
  return (size_t)(options->kind == MPMC_KIND_ELASTIC ? options->capacity * options->parts
                                                     : options->capacity);
}

/* `count` elements in a heap block of exactly their size, at an odd address: a sanitizer sees every
 * byte read or written beyond them. */
typedef struct array {
  unsigned char *block, *items;
  size_t bytes;
} array;
static array array_of(size_t count, size_t size) {
  array a = {malloc(count * size + 1), NULL, count * size};
  CHECK(a.block != NULL);
  a.items = a.block + 1;
  return a;
}
static void fill(array a, uint64_t seed) {
  for (size_t i = 0; i < a.bytes; ++i) a.items[i] = (unsigned char)((seed + i) * 31 + i / 251);
}

/* Takes `count` elements, in as many calls as it needs: an elastic queue ends one with its segment. */
static void pop_all(mpmc_queue* out, unsigned char* to, uint64_t count, int timed) {
  const uint32_t size = mpmc_element_size(out);
  uint64_t done = 0;
  while (done < count) {
    unsigned char* const at = to + done * size;
    const uint64_t left = count - done;
    const int64_t n = timed ? mpmc_pop_n_for(out, at, left, 0) : mpmc_pop_n(out, at, left);
    CHECK(n > 0 && (uint64_t)n <= left);
    done += (uint64_t)n;
  }
}

static void arrays_arrive_whole(const mpmc_options* options, ends q) {
  const size_t most = room(options);
  const array in = array_of(most, options->element_size);
  const array out = array_of(most, options->element_size);
  for (size_t count = 1; count <= most; ++count) {
    const int timed = count % 2;
    const array sent = {in.block, in.items, count * options->element_size};
    fill(sent, count);
    const int64_t pushed = timed ? mpmc_push_n_for(q.in, in.items, count, MPMC_FOREVER - 1)
                                 : mpmc_push_n(q.in, in.items, count);
    CHECK(pushed == (int64_t)count);
    CHECK(mpmc_size_approx(q.queue) == count);
    pop_all(q.out, out.items, count, timed);
    CHECK(memcmp(in.items, out.items, sent.bytes) == 0);
  }
  CHECK(mpmc_size_approx(q.queue) == 0);
  free(in.block);
  free(out.block);
}

/* More than fits: what fits goes in, and the rest is the caller's. Where a run of elements is less than
 * the queue (a segment), the time can be up with room left, and the next call goes on. The array ends where the queue does,
 * so a sanitizer sees a push that reads an element before it has a slot. */
static void a_push_stops_at_the_timeout(const mpmc_options* options, ends q, uint64_t timeout,
                                        uint64_t count) {
  const size_t most = room(options);
  const array in = array_of(most, options->element_size);
  const array out = array_of(most, options->element_size);
  fill(in, timeout);
  size_t sent = 0;
  while (sent < most) {
    const unsigned char* rest = in.items + sent * options->element_size;
    const int64_t n = mpmc_push_n_for(q.in, rest, count - sent, timeout);
    CHECK(n > 0);
    if (n <= 0) break;
    if (timeout == 0) CHECK((uint64_t)n == options->capacity); /* one run, with room left or not */
    sent += (size_t)n;
  }
  CHECK(sent == most);
  CHECK(mpmc_push_n_for(q.in, in.items, count, timeout) == -MPMC_TIMEOUT); /* never -MPMC_FULL */
  CHECK(mpmc_push_n_for(q.in, in.items, 1, timeout) == -MPMC_TIMEOUT);
  CHECK(mpmc_size_approx(q.queue) == most);
  pop_all(q.out, out.items, most, 1);
  CHECK(memcmp(in.items, out.items, in.bytes) == 0);
  free(in.block);
  free(out.block);
}

/* It waits for the first element only: two are there, three are asked for. */
static void a_pop_takes_what_is_there(const mpmc_options* options, ends q, uint64_t timeout) {
  const size_t size = options->element_size;
  const array in = array_of(2, size);
  const array out = array_of(3, size);
  fill(in, 1);
  memset(out.items, 0xee, out.bytes);
  CHECK(mpmc_pop_n_for(q.out, out.items, 3, timeout) == -MPMC_TIMEOUT); /* never -MPMC_EMPTY */
  for (size_t i = 0; i < out.bytes; ++i) CHECK(out.items[i] == 0xee);
  CHECK(mpmc_push_n(q.in, in.items, 2) == 2);
  /* Through a fresh elastic queue: both are in one segment. */
  CHECK(mpmc_pop_n_for(q.out, out.items, UINT64_MAX, MPMC_FOREVER) == 2);
  CHECK(memcmp(in.items, out.items, in.bytes) == 0);
  for (size_t i = in.bytes; i < out.bytes; ++i) CHECK(out.items[i] == 0xee);
  free(in.block);
  free(out.block);
}

static void nothing_to_move(ends q) {
  CHECK(mpmc_push_n(q.in, NULL, 0) == 0 && mpmc_push_n_for(q.in, NULL, 0, MPMC_FOREVER) == 0);
  CHECK(mpmc_pop_n(q.out, NULL, 0) == 0 && mpmc_pop_n_for(q.out, NULL, 0, MPMC_FOREVER) == 0);
}

static void refused(mpmc_queue* queue, int push, int pop) {
  unsigned char item[MPMC_ELEMENT_SIZE_MAX] = {7};
  if (push) {
    CHECK(mpmc_push_n(queue, item, 1) == -MPMC_INVALID);
    CHECK(mpmc_push_n_for(queue, item, 1, MPMC_FOREVER) == -MPMC_INVALID);
  }
  if (pop) {
    CHECK(mpmc_pop_n(queue, item, 1) == -MPMC_INVALID);
    CHECK(mpmc_pop_n_for(queue, item, 1, MPMC_FOREVER) == -MPMC_INVALID);
  }
  CHECK(item[0] == 7);
}

static void arguments_are_checked(ends q) {
  refused(NULL, 1, 1);
  CHECK(mpmc_push_n(NULL, NULL, 0) == -MPMC_INVALID && mpmc_pop_n(NULL, NULL, 0) == -MPMC_INVALID);
  CHECK(mpmc_push_n(q.in, NULL, 1) == -MPMC_INVALID);
  CHECK(mpmc_push_n_for(q.in, NULL, 1, MPMC_FOREVER) == -MPMC_INVALID);
  CHECK(mpmc_pop_n(q.out, NULL, 1) == -MPMC_INVALID);
  CHECK(mpmc_pop_n_for(q.out, NULL, 1, MPMC_FOREVER) == -MPMC_INVALID);
  if (q.in != q.queue) {
    refused(q.out, 1, 0);
    refused(q.in, 0, 1);
  }
}

/* For ever is not waited for once the queue is closed. */
static void closed(const mpmc_options* options, ends q) {
  const array in = array_of(3, options->element_size);
  const array out = array_of(3, options->element_size);
  fill(in, 3);
  CHECK(mpmc_push_n(q.in, in.items, 3) == 3);
  CHECK(mpmc_close(q.queue) == MPMC_OK);
  CHECK(mpmc_push_n(q.in, in.items, 3) == -MPMC_CLOSED);
  CHECK(mpmc_push_n_for(q.in, in.items, 3, 0) == -MPMC_CLOSED);
  CHECK(mpmc_push_n_for(q.in, in.items, 3, MPMC_FOREVER) == -MPMC_CLOSED);
  pop_all(q.out, out.items, 3, 0); /* what is left still comes */
  CHECK(memcmp(in.items, out.items, in.bytes) == 0);
  CHECK(mpmc_pop_n(q.out, out.items, 3) == -MPMC_CLOSED);
  CHECK(mpmc_pop_n_for(q.out, out.items, 3, 0) == -MPMC_CLOSED);
  CHECK(mpmc_pop_n_for(q.out, out.items, 3, MPMC_FOREVER) == -MPMC_CLOSED);
  nothing_to_move(q);
  free(in.block);
  free(out.block);
}

static void every_case(const mpmc_options* options, ends (*open)(const mpmc_options*)) {
  /* Long enough to sleep, and too short to wait for. */
  static const uint64_t timeouts[] = {0, 1, 200 * 1000};
  ends q = open(options);
  errno = 1234;
  nothing_to_move(q);
  arguments_are_checked(q);
  for (size_t i = 0; i < sizeof timeouts / sizeof timeouts[0]; ++i) {
    a_pop_takes_what_is_there(options, q, timeouts[i]);
  }
  arrays_arrive_whole(options, q);
  destroy(q);
  for (size_t i = 0; i < sizeof timeouts / sizeof timeouts[0]; ++i) {
    q = open(options); /* a fresh one: an elastic queue then holds all it can */
    a_push_stops_at_the_timeout(options, q, timeouts[i], room(options) + 1);
    destroy(q);
    q = open(options);
    a_push_stops_at_the_timeout(options, q, timeouts[i], UINT64_MAX);
    destroy(q);
  }
  q = open(options);
  closed(options, q);
  destroy(q);
  CHECK(errno == 1234);
}

int main(void) {
  static const uint32_t sizes[] = {1, 8, 24, 100, MPMC_ELEMENT_SIZE_MAX};
  for (uint32_t kind = 0; kind < kinds; ++kind) {
    for (uint32_t wait = MPMC_WAIT_SLEEP; wait <= MPMC_WAIT_SPIN; ++wait) {
      for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; ++s) {
        mpmc_options options = kind_of(kind, slots, sizes[s], parts);
        options.wait = wait;
        every_case(&options, open_ends);
        if (kind == MPMC_KIND_SHARDED) continue;
        every_case(&options, without_ends);
        options.flags = MPMC_SINGLE_PRODUCER | MPMC_SINGLE_CONSUMER;
        every_case(&options, without_ends);
      }
    }
  }
  const mpmc_options options = kind_of(MPMC_KIND_SHARDED, slots, 8, parts);
  mpmc_queue* queue = create(&options);
  refused(queue, 1, 1); /* a sharded queue is used through ends */
  mpmc_destroy(queue);
  return 0;
}
