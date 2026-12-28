/* The operations on one thread: what they copy, what they report, what they leave alone. */
#include <errno.h>
#include <string.h>

#include "support.h"

enum { slots = 8, laps = 3 };

static unsigned char byte_of(uint64_t element, size_t at) {
  return (unsigned char)(element * 31 + at * 7 + 1);
}
/* `count` elements in a heap block of exactly their size, at an odd address: a sanitizer sees every
 * byte read or written beyond them. */
static unsigned char* exact_array(size_t count, size_t size, unsigned char** block) {
  *block = malloc(count * size + 1);
  CHECK(*block != NULL);
  return *block + 1;
}

static void elements_arrive_whole(const mpmc_options* options) {
  const size_t size = options->element_size;
  mpmc_queue* queue = create(options);
  CHECK(mpmc_element_size(queue) == size);
  unsigned char *in_block, *out_block;
  unsigned char* in = exact_array(1, size, &in_block);
  unsigned char* out = exact_array(1, size, &out_block);
  uint64_t pushed = 0;
  uint64_t popped = 0;
  for (int lap = 0; lap < laps; ++lap) {
    for (int i = 0; i < slots; ++i, ++pushed) {
      for (size_t at = 0; at < size; ++at) in[at] = byte_of(pushed, at);
      CHECK((i % 2 ? mpmc_try_push(queue, in) : mpmc_push(queue, in)) == MPMC_OK);
    }
    CHECK(mpmc_size_approx(queue) == slots);
    CHECK(mpmc_try_push(queue, in) == MPMC_FULL);
    CHECK(mpmc_push_for(queue, in, 0) == MPMC_TIMEOUT);
    for (int i = 0; i < slots; ++i, ++popped) {
      CHECK((i % 2 ? mpmc_try_pop(queue, out) : mpmc_pop(queue, out)) == MPMC_OK);
      for (size_t at = 0; at < size; ++at) CHECK(out[at] == byte_of(popped, at));
    }
    memset(out, 0xee, size);
    CHECK(mpmc_try_pop(queue, out) == MPMC_EMPTY);
    CHECK(mpmc_pop_for(queue, out, 0) == MPMC_TIMEOUT);
    for (size_t at = 0; at < size; ++at) CHECK(out[at] == 0xee);
  }
  free(in_block);
  free(out_block);
  mpmc_destroy(queue);
}

static void arrays_arrive_whole(const mpmc_options* options) {
  const size_t size = options->element_size;
  mpmc_queue* queue = create(options);
  unsigned char *in_block, *out_block;
  unsigned char* in = exact_array(slots + 2, size, &in_block);
  unsigned char* out = exact_array(slots, size, &out_block);
  uint64_t first = 0;
  for (uint64_t batch = 1; batch <= slots; first += batch, ++batch) {
    for (size_t at = 0; at < batch * size; ++at) in[at] = byte_of(first + at / size, at % size);
    CHECK(mpmc_try_push_n(queue, in, batch) == (int64_t)batch);
    CHECK(mpmc_try_pop_n(queue, out, batch) == (int64_t)batch);
    CHECK(memcmp(in, out, batch * size) == 0);
  }
  memset(in, 1, (slots + 2) * size);
  CHECK(mpmc_try_push_n(queue, in, slots + 2) == slots); /* a prefix */
  CHECK(mpmc_try_push_n(queue, in, 1) == -MPMC_FULL);
  CHECK(mpmc_try_pop_n(queue, out, 3) == 3);
  CHECK(mpmc_try_push_n(queue, in, UINT64_MAX) == 3); /* reads no more than it accepts */
  CHECK(mpmc_try_pop_n(queue, out, UINT64_MAX) == slots);
  CHECK(mpmc_try_pop_n(queue, out, 1) == -MPMC_EMPTY);
  free(in_block);
  free(out_block);
  mpmc_destroy(queue);
}

static void every_size(void) {
  for (uint32_t size = 1; size <= MPMC_ELEMENT_SIZE_MAX; size += size < 70 ? 1 : 59) {
    for (uint32_t wait = MPMC_WAIT_SLEEP; wait <= MPMC_WAIT_SPIN; ++wait) {
      for (uint32_t flags = 0; flags < 4; ++flags) {
        mpmc_options options = options_of(slots, size);
        options.wait = wait;
        options.flags = flags;
        elements_arrive_whole(&options);
        arrays_arrive_whole(&options);
      }
    }
  }
}

static void closing(uint32_t flags, uint32_t wait) {
  mpmc_options options = options_of(4, 4);
  options.flags = flags;
  options.wait = wait;
  mpmc_queue* queue = create(&options);
  uint32_t in[3] = {7, 8, 9};
  uint32_t out[3] = {0, 0, 0};
  CHECK(mpmc_try_push_n(queue, in, 3) == 3);
  CHECK(mpmc_is_closed(queue) == 0);
  CHECK(mpmc_close(queue) == MPMC_OK);
  CHECK(mpmc_close(queue) == MPMC_OK);
  CHECK(mpmc_is_closed(queue) == 1);
  CHECK(mpmc_try_push(queue, in) == MPMC_CLOSED);
  CHECK(mpmc_push(queue, in) == MPMC_CLOSED);
  CHECK(mpmc_push_for(queue, in, 0) == MPMC_CLOSED);
  CHECK(mpmc_try_push_n(queue, in, 3) == -MPMC_CLOSED);

  CHECK(mpmc_try_pop_n(queue, out, 2) == 2);
  CHECK(mpmc_pop(queue, out + 2) == MPMC_OK);
  CHECK(memcmp(in, out, sizeof in) == 0);
  CHECK(mpmc_try_pop(queue, out) == MPMC_CLOSED);
  CHECK(mpmc_pop(queue, out) == MPMC_CLOSED);
  CHECK(mpmc_pop_for(queue, out, MPMC_FOREVER) == MPMC_CLOSED);
  CHECK(mpmc_try_pop_n(queue, out, 3) == -MPMC_CLOSED);
  CHECK(memcmp(in, out, sizeof in) == 0);
  mpmc_destroy(queue);
}

static void null_arguments(void) {
  mpmc_options options = options_of(4, 4);
  mpmc_queue* queue = create(&options);
  uint32_t item = 1;
  CHECK(mpmc_try_push(NULL, &item) == MPMC_INVALID && mpmc_try_push(queue, NULL) == MPMC_INVALID);
  CHECK(mpmc_try_pop(NULL, &item) == MPMC_INVALID && mpmc_try_pop(queue, NULL) == MPMC_INVALID);
  CHECK(mpmc_push(NULL, &item) == MPMC_INVALID && mpmc_push(queue, NULL) == MPMC_INVALID);
  CHECK(mpmc_pop(NULL, &item) == MPMC_INVALID && mpmc_pop(queue, NULL) == MPMC_INVALID);
  CHECK(mpmc_push_for(NULL, &item, 1) == MPMC_INVALID);
  CHECK(mpmc_push_for(queue, NULL, 1) == MPMC_INVALID);
  CHECK(mpmc_pop_for(NULL, &item, 1) == MPMC_INVALID);
  CHECK(mpmc_pop_for(queue, NULL, 1) == MPMC_INVALID);
  CHECK(mpmc_try_push_n(NULL, &item, 1) == -MPMC_INVALID);
  CHECK(mpmc_try_push_n(queue, NULL, 1) == -MPMC_INVALID);
  CHECK(mpmc_try_pop_n(NULL, &item, 1) == -MPMC_INVALID);
  CHECK(mpmc_try_pop_n(queue, NULL, 1) == -MPMC_INVALID);
  CHECK(mpmc_try_push_n(queue, NULL, 0) == 0 && mpmc_try_pop_n(queue, NULL, 0) == 0);
  CHECK(mpmc_close(NULL) == MPMC_INVALID);
  CHECK(mpmc_is_closed(NULL) == 0);
  CHECK(mpmc_capacity(NULL) == 0 && mpmc_size_approx(NULL) == 0 && mpmc_element_size(NULL) == 0);
  CHECK(mpmc_size_approx(queue) == 0);
  mpmc_destroy(queue);
}

static void errno_survives(void) {
  errno = 1234;
  mpmc_options options = options_of(1, 8);
  mpmc_queue* queue = create(&options);
  uint64_t item = 5;
  CHECK(mpmc_push(queue, &item) == MPMC_OK);
  CHECK(mpmc_push_for(queue, &item, 1000 * 1000) == MPMC_TIMEOUT); /* long enough to sleep */
  CHECK(mpmc_pop(queue, &item) == MPMC_OK);
  CHECK(mpmc_pop_for(queue, &item, 1000 * 1000) == MPMC_TIMEOUT);
  mpmc_destroy(queue);
  CHECK(errno == 1234);
}

int main(void) {
  every_size();
  for (uint32_t flags = 0; flags < 4; ++flags) {
    closing(flags, MPMC_WAIT_SLEEP);
    closing(flags, MPMC_WAIT_SPIN);
  }
  null_arguments();
  errno_survives();
  return 0;
}
