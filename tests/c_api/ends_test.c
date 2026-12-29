/* Ends, the same for every kind of queue: which functions work on them, what closing and destroying
 * one does, and that nothing depends on the order in which a queue and its ends are destroyed. */
#include <errno.h>

#include "support.h"

static mpmc_queue* small(uint32_t kind) {
  const mpmc_options options = kind_of(kind, 4, 8, 2);
  return create(&options);
}

static void each_end_has_one_direction(uint32_t kind) {
  mpmc_queue* queue = small(kind);
  mpmc_queue* in = open_producer(queue);
  mpmc_queue* out = open_consumer(queue);
  uint64_t item = 7;
  CHECK(mpmc_push(in, &item) == MPMC_OK);
  CHECK(mpmc_try_pop(in, &item) == MPMC_INVALID && mpmc_pop(in, &item) == MPMC_INVALID);
  CHECK(mpmc_pop_for(in, &item, 1) == MPMC_INVALID);
  CHECK(mpmc_try_pop_n(in, &item, 1) == -MPMC_INVALID);
  CHECK(mpmc_try_push(out, &item) == MPMC_INVALID && mpmc_push(out, &item) == MPMC_INVALID);
  CHECK(mpmc_push_for(out, &item, 1) == MPMC_INVALID);
  CHECK(mpmc_try_push_n(out, &item, 1) == -MPMC_INVALID);
  CHECK(mpmc_try_push_n(out, NULL, 0) == 0 && mpmc_try_pop_n(in, NULL, 0) == 0);
  CHECK(mpmc_try_push(in, NULL) == MPMC_INVALID && mpmc_try_pop(out, NULL) == MPMC_INVALID);

  /* The numbers are the queue's, whichever end is asked. */
  const mpmc_queue* all[] = {queue, in, out};
  for (int i = 0; i < 3; ++i) {
    CHECK(mpmc_size_approx(all[i]) == 1);
    CHECK(mpmc_capacity(all[i]) == mpmc_capacity(queue));
    CHECK(mpmc_parts(all[i]) == mpmc_parts(queue));
    CHECK(mpmc_element_size(all[i]) == 8);
    CHECK(mpmc_is_closed(all[i]) == 0);
  }
  item = 0;
  CHECK(mpmc_pop(out, &item) == MPMC_OK && item == 7);
  mpmc_destroy(out);
  mpmc_destroy(in);
  mpmc_destroy(queue);
}

static void arguments_are_checked(uint32_t kind) {
  mpmc_queue* queue = small(kind);
  mpmc_queue* end = queue; /* not NULL, to see that failure clears it */
  CHECK(mpmc_open_producer(NULL, &end) == MPMC_INVALID && end == NULL);
  end = queue;
  CHECK(mpmc_open_consumer(NULL, &end) == MPMC_INVALID && end == NULL);
  CHECK(mpmc_open_producer(queue, NULL) == MPMC_INVALID);
  CHECK(mpmc_open_consumer(queue, NULL) == MPMC_INVALID);
  CHECK(mpmc_parts(NULL) == 0);
  mpmc_destroy(queue);
}

/* Destroying an end frees the end. Closing one closes the queue. */
static void destroying_is_not_closing(uint32_t kind) {
  mpmc_queue* queue = small(kind);
  mpmc_queue* in = open_producer(queue);
  uint64_t item = 1;
  CHECK(mpmc_push(in, &item) == MPMC_OK);
  mpmc_destroy(in);
  CHECK(mpmc_is_closed(queue) == 0);
  in = open_producer(queue);
  item = 2;
  CHECK(mpmc_push(in, &item) == MPMC_OK);

  CHECK(mpmc_close(in) == MPMC_OK && mpmc_close(in) == MPMC_OK);
  CHECK(mpmc_is_closed(queue) == 1 && mpmc_is_closed(in) == 1);
  CHECK(mpmc_push(in, &item) == MPMC_CLOSED && mpmc_try_push_n(in, &item, 1) == -MPMC_CLOSED);
  mpmc_queue* late = open_producer(queue); /* opens, and is told */
  CHECK(mpmc_push(late, &item) == MPMC_CLOSED);

  mpmc_queue* out = open_consumer(queue); /* after the close: what is left is still there */
  uint64_t sum = 0;
  while (mpmc_pop(out, &item) == MPMC_OK) sum += item;
  CHECK(sum == 3);
  CHECK(mpmc_try_pop(out, &item) == MPMC_CLOSED && mpmc_try_pop_n(out, &item, 1) == -MPMC_CLOSED);
  mpmc_destroy(late);
  mpmc_destroy(in);
  mpmc_destroy(out);
  mpmc_destroy(queue);
}

/* Every order of destruction. A garbage collector picks any of them. A sanitizer sees a use after
 * free and a leak. */
static void any_order_of_destruction(uint32_t kind) {
  static const int orders[6][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2},
                                   {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
  for (int i = 0; i < 6; ++i) {
    mpmc_queue* queue = small(kind);
    mpmc_queue* held[3] = {queue, open_producer(queue), open_consumer(queue)};
    uint64_t item = 5;
    CHECK(mpmc_push(held[1], &item) == MPMC_OK);
    for (int k = 0; k < 3; ++k) mpmc_destroy(held[orders[i][k]]);
  }
}

/* The queue's own pointer goes first, and its ends do everything it did. */
static void ends_outlive_the_queue(uint32_t kind) {
  mpmc_queue* queue = small(kind);
  mpmc_queue* in = open_producer(queue);
  mpmc_destroy(queue);
  mpmc_queue* out = open_consumer(in); /* an end of an end is one of the queue */
  mpmc_queue* second = open_producer(out);
  uint64_t item = 1;
  CHECK(mpmc_push(in, &item) == MPMC_OK && mpmc_push(second, &item) == MPMC_OK);
  mpmc_destroy(in);
  CHECK(mpmc_size_approx(second) == 2);
  CHECK(mpmc_pop(out, &item) == MPMC_OK && mpmc_pop(out, &item) == MPMC_OK);
  CHECK(mpmc_close(out) == MPMC_OK);
  CHECK(mpmc_push(second, &item) == MPMC_CLOSED && mpmc_pop(out, &item) == MPMC_CLOSED);
  mpmc_destroy(second);
  mpmc_destroy(out);
}

/* More ends than shards, and more than anybody needs. */
static void many_ends(uint32_t kind) {
  enum { ends = 100 };
  const mpmc_options options = kind_of(kind, 256, 8, 3);
  mpmc_queue* queue = create(&options);
  mpmc_queue* in[ends];
  mpmc_queue* out[ends];
  errno = 1234;
  for (uint64_t i = 0; i < ends; ++i) {
    in[i] = open_producer(queue);
    out[i] = open_consumer(queue);
    CHECK(mpmc_push(in[i], &i) == MPMC_OK);
  }
  uint64_t sum = 0;
  for (int i = 0; i < ends; ++i) {
    uint64_t item;
    CHECK(mpmc_pop(out[i], &item) == MPMC_OK); /* whichever shard it is in */
    sum += item;
    mpmc_destroy(in[i]);
    mpmc_destroy(out[i]);
  }
  CHECK(sum == ends * (ends - 1) / 2);
  CHECK(errno == 1234);
  mpmc_destroy(queue);
}

int main(void) {
  for (uint32_t kind = 0; kind < kinds; ++kind) {
    each_end_has_one_direction(kind);
    arguments_are_checked(kind);
    destroying_is_not_closing(kind);
    any_order_of_destruction(kind);
    ends_outlive_the_queue(kind);
    many_ends(kind);
  }
  return 0;
}
