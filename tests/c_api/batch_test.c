/* Whole batches through the C interface: every length, with each element in its place and no byte
 * written outside the array. The sizes are the ends of each size class of src/kinds.hpp. */
#include <string.h>

#include "support.h"

enum { longest = 70, guard = 8, largest = 1024 };

/* Element `i` of a batch: no two equal, in no byte. */
static unsigned char byte_of(unsigned batch, size_t i, size_t at) {
  return (unsigned char)(batch * 31u + i * 7u + at * 3u + 1u);
}

static void check_batches(mpmc_queue* in, mpmc_queue* out, size_t size) {
  static unsigned char from[guard + longest * largest + guard];
  static unsigned char to[guard + longest * largest + guard];
  for (unsigned n = 1; n <= longest; ++n) {
    for (size_t i = 0; i < n; ++i) {
      for (size_t at = 0; at < size; ++at) from[guard + i * size + at] = byte_of(n, i, at);
    }
    memset(to, 0xa5, sizeof to);
    /* One call moves a whole batch, except where a segment or a shard ends: then the rest. */
    for (size_t sent = 0; sent < n;) {
      const int64_t moved = mpmc_try_push_n(in, from + guard + sent * size, n - sent);
      CHECK(moved > 0);
      sent += (size_t)moved;
    }
    for (size_t got = 0; got < n;) {
      const int64_t moved = mpmc_try_pop_n(out, to + guard + got * size, longest - got);
      CHECK(moved > 0);
      got += (size_t)moved;
    }
    CHECK(memcmp(to + guard, from + guard, n * size) == 0);
    for (size_t i = 0; i < guard; ++i) CHECK(to[i] == 0xa5 && to[guard + n * size + i] == 0xa5);
  }
}

int main(void) {
  static const uint32_t sizes[] = {1,  3,  4,  7,   8,   9,   16,  17,   24,
                                   32, 33, 64, 100, 128, 200, 257, 1000, largest};
  for (uint32_t kind = 0; kind < kinds; ++kind) {
    for (size_t i = 0; i < sizeof sizes / sizeof *sizes; ++i) {
      const mpmc_options options = kind_of(kind, 128, sizes[i], 2);
      mpmc_queue* queue = create(&options);
      if (kind == MPMC_KIND_SHARDED) {
        /* The second producer's shard is not the home of the first consumer. */
        mpmc_queue* first = open_producer(queue);
        mpmc_queue* second = open_producer(queue);
        mpmc_queue* consumer = open_consumer(queue);
        check_batches(first, consumer, sizes[i]);
        check_batches(second, consumer, sizes[i]);
        mpmc_destroy(consumer);
        mpmc_destroy(second);
        mpmc_destroy(first);
      } else {
        check_batches(queue, queue, sizes[i]);
      }
      mpmc_destroy(queue);
    }
  }
  return 0;
}
