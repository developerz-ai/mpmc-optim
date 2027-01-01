/* The kinds of queue on one thread, through ends: what each holds, in which order, and what it says
 * when it is full, empty or closed. What all kinds share is written once and runs on all four. */
#include <errno.h>
#include <string.h>

#include "support.h"

enum { segments = 3, slots = 8 };

static void fill(unsigned char* element, size_t size, uint64_t number) {
  for (size_t at = 0; at < size; ++at) element[at] = (unsigned char)(number * 31 + at * 7 + 1);
}

/* Heap blocks of exactly one element at an odd address: a sanitizer sees every byte too many. */
static void elements_arrive_whole(const mpmc_options* options) {
  const size_t size = options->element_size;
  mpmc_queue* queue = create(options);
  mpmc_queue* in = open_producer(queue);
  mpmc_queue* out = open_consumer(queue);
  unsigned char* sent = malloc(size + 1);
  unsigned char* got = malloc(size + 1);
  unsigned char* many = malloc(slots * size + 1);
  CHECK(sent != NULL && got != NULL && many != NULL);

  uint64_t pushed = 0;
  uint64_t popped = 0;
  for (int lap = 0; lap < 5; ++lap) {
    for (int i = 0; i < slots; ++i, ++pushed) {
      fill(sent + 1, size, pushed);
      CHECK((i % 2 ? mpmc_try_push(in, sent + 1) : mpmc_push(in, sent + 1)) == MPMC_OK);
    }
    CHECK(mpmc_size_approx(out) == slots);
    for (int i = 0; i < slots; ++i, ++popped) {
      fill(sent + 1, size, popped);
      CHECK((i % 2 ? mpmc_try_pop(out, got + 1) : mpmc_pop(out, got + 1)) == MPMC_OK);
      CHECK(memcmp(sent + 1, got + 1, size) == 0);
    }
    memset(got + 1, 0xee, size);
    CHECK(mpmc_try_pop(out, got + 1) == MPMC_EMPTY);
    CHECK(mpmc_pop_for(out, got + 1, 0) == MPMC_TIMEOUT);
    CHECK(mpmc_try_pop_n(out, got + 1, 1) == -MPMC_EMPTY);
    for (size_t at = 0; at < size; ++at) CHECK(got[1 + at] == 0xee);

    for (size_t i = 0; i < slots; ++i) fill(many + 1 + i * size, size, pushed + i);
    uint64_t n = 0;
    while (n < slots) { /* an elastic queue ends a call with its segment */
      const int64_t taken = mpmc_try_push_n(in, many + 1 + n * size, slots - n);
      CHECK(taken > 0);
      n += (uint64_t)taken;
    }
    pushed += slots;
    while (popped < pushed) {
      const int64_t taken = mpmc_try_pop_n(out, many + 1, slots);
      CHECK(taken > 0 && taken <= slots);
      for (int64_t i = 0; i < taken; ++i, ++popped) {
        fill(sent + 1, size, popped);
        CHECK(memcmp(sent + 1, many + 1 + (size_t)i * size, size) == 0);
      }
    }
  }
  free(sent);
  free(got);
  free(many);
  mpmc_destroy(in);
  mpmc_destroy(out);
  mpmc_destroy(queue);
}

static void every_size(uint32_t kind) {
  for (uint32_t size = 1; size <= MPMC_ELEMENT_SIZE_MAX; size += size < 140 ? 1 : 52) {
    for (uint32_t wait = MPMC_WAIT_SLEEP; wait <= MPMC_WAIT_SPIN; ++wait) {
      mpmc_options options = kind_of(kind, slots, size, segments);
      options.wait = wait;
      elements_arrive_whole(&options);
    }
  }
}

/* The library adds up beforehand what a queue will take. Where the sum is too small, it aborts. */
static void every_shape(uint32_t kind) {
  static const uint32_t sizes[] = {8, 32, 128, 1024};
  static const uint32_t parts[] = {1, 2, 7, 8, 9, 24, 25, 56, 57, 121, 1000, MPMC_PARTS_MAX};
  for (size_t p = 0; p < sizeof parts / sizeof parts[0]; ++p) {
    for (size_t s = 0; s < sizeof sizes / sizeof sizes[0]; ++s) {
      for (uint64_t capacity = 1; capacity <= 64; capacity *= 4) {
        if (parts[p] >= 1000 && capacity > 4) continue;
        for (uint32_t memory = MPMC_MEMORY_LAZY; memory <= MPMC_MEMORY_HUGE; ++memory) {
          if (memory == MPMC_MEMORY_HUGE && parts[p] > 9) continue;
          mpmc_options options = kind_of(kind, capacity, sizes[s], parts[p]);
          options.memory = memory;
          options.wait = p % 2 ? MPMC_WAIT_SLEEP : MPMC_WAIT_SPIN;
          mpmc_queue* queue = create(&options);
          CHECK(mpmc_parts(queue) == (options.parts != 0 ? options.parts : 1));
          CHECK(mpmc_capacity(queue) == capacity * mpmc_parts(queue));
          mpmc_destroy(queue);
        }
      }
    }
    if (kind == MPMC_KIND_BOUNDED || kind == MPMC_KIND_LOCK_FREE) return; /* no parts */
  }
}

static uint64_t push_until_full(mpmc_queue* in, uint64_t first) {
  uint64_t next = first;
  mpmc_status status;
  while ((status = mpmc_try_push(in, &next)) == MPMC_OK) ++next;
  CHECK(status == MPMC_FULL);
  CHECK(mpmc_push_for(in, &next, 0) == MPMC_TIMEOUT);
  CHECK(mpmc_try_push_n(in, &next, 1) == -MPMC_FULL);
  return next - first;
}

/* First in, first out over all segments, for as long as there are free ones. */
static void elastic_grows_to_its_limit(void) {
  const mpmc_options options = kind_of(MPMC_KIND_ELASTIC, slots, 8, segments);
  mpmc_queue* queue = create(&options);
  CHECK(mpmc_capacity(queue) == segments * slots);
  uint64_t popped = 0;
  uint64_t pushed = 0;
  uint64_t out;
  for (int lap = 0; lap < 10; ++lap) {
    pushed += push_until_full(queue, pushed);
    CHECK(pushed - popped > (segments - 1) * slots); /* the promise of mpmc.h */
    CHECK(pushed - popped <= mpmc_capacity(queue));
    if (lap == 0) CHECK(pushed == mpmc_capacity(queue));
    const uint64_t left = (uint64_t)lap % 5; /* start the next lap inside a segment */
    for (; popped + left < pushed; ++popped) {
      CHECK(mpmc_try_pop(queue, &out) == MPMC_OK && out == popped);
    }
  }
  mpmc_destroy(queue); /* with elements inside */
}

static void elastic_bulk_calls_stay_in_a_segment(void) {
  const mpmc_options options = kind_of(MPMC_KIND_ELASTIC, 4, 8, 2);
  mpmc_queue* queue = create(&options);
  uint64_t items[8] = {0, 1, 2, 3, 4, 5, 6, 7};
  uint64_t out[8] = {0};
  CHECK(mpmc_try_push_n(queue, items, 3) == 3);
  CHECK(mpmc_try_push_n(queue, items + 3, 5) == 1);
  CHECK(mpmc_try_push_n(queue, items + 4, UINT64_MAX) == 4);
  CHECK(mpmc_try_push_n(queue, items, 1) == -MPMC_FULL);
  CHECK(mpmc_try_pop_n(queue, out, UINT64_MAX) == 4);
  CHECK(mpmc_try_pop_n(queue, out + 4, 8) == 4);
  CHECK(memcmp(items, out, sizeof items) == 0);
  mpmc_destroy(queue);
}

static void lock_free_holds_its_capacity(uint32_t flags) {
  mpmc_options options = kind_of(MPMC_KIND_LOCK_FREE, 5, 8, 0);
  options.flags = flags;
  mpmc_queue* queue = create(&options);
  uint64_t next = 0;
  for (uint64_t lap = 0; lap < 9; ++lap) {
    CHECK(push_until_full(queue, lap * 8) == 8);
    for (int i = 0; i < 8; ++i, ++next) {
      uint64_t out;
      CHECK(mpmc_try_pop(queue, &out) == MPMC_OK && out == next);
    }
  }
  mpmc_destroy(queue);
}

/* Two producer ends take the two shards in turn. One of them full says nothing about the other. */
static void sharded_fills_shard_by_shard(void) {
  const mpmc_options options = kind_of(MPMC_KIND_SHARDED, 4, 8, 2);
  mpmc_queue* queue = create(&options);
  mpmc_queue* in[2] = {open_producer(queue), open_producer(queue)};
  mpmc_queue* out = open_consumer(queue);
  CHECK(mpmc_capacity(queue) == 8 && mpmc_capacity(in[0]) == 8 && mpmc_capacity(out) == 8);
  uint64_t next[2] = {0, 1000};
  for (int lap = 0; lap < 9; ++lap) {
    CHECK(push_until_full(in[0], (uint64_t)lap * 4) == 4);
    CHECK(mpmc_size_approx(queue) == 4 && mpmc_size_approx(in[1]) == 4);
    CHECK(push_until_full(in[1], (uint64_t)lap * 4 + 1000) == 4);
    for (int i = 0; i < 8; ++i) { /* each producer's in order, between the two any order */
      uint64_t element;
      CHECK(mpmc_pop(out, &element) == MPMC_OK);
      const int producer = element >= 1000;
      CHECK(element == next[producer]);
      ++next[producer];
    }
    CHECK(mpmc_try_pop(out, next) == MPMC_EMPTY);
  }
  mpmc_destroy(queue);
  mpmc_destroy(in[0]);
  mpmc_destroy(in[1]);
  mpmc_destroy(out);
}

/* What mpmc.h asks callers to rely on: consumer ends opened in a row have a shard of their own each, so
 * mpmc_parts of them take from every shard, even while no shard runs empty. */
static void as_many_consumer_ends_as_parts_cover_all_shards(void) {
  enum { shards = 5 };
  const mpmc_options options = kind_of(MPMC_KIND_SHARDED, 4, 8, shards);
  mpmc_queue* queue = create(&options);
  CHECK(mpmc_parts(queue) == shards);
  mpmc_queue *in[shards], *out[shards];
  for (uint64_t i = 0; i < shards; ++i) {
    in[i] = open_producer(queue);
    out[i] = open_consumer(queue);
    CHECK(mpmc_push(in[i], &i) == MPMC_OK && mpmc_push(in[i], &i) == MPMC_OK);
  }
  unsigned seen = 0;
  for (int i = 0; i < shards; ++i) {
    uint64_t shard;
    CHECK(mpmc_pop(out[i], &shard) == MPMC_OK && shard < shards);
    seen |= 1u << shard;
  }
  CHECK(seen == (1u << shards) - 1);
  for (int i = 0; i < shards; ++i) {
    mpmc_destroy(in[i]);
    mpmc_destroy(out[i]);
  }
  mpmc_destroy(queue);
}

static void sharded_needs_ends(void) {
  const mpmc_options options = kind_of(MPMC_KIND_SHARDED, 4, 8, 2);
  mpmc_queue* queue = create(&options);
  uint64_t item = 1;
  CHECK(mpmc_try_push(queue, &item) == MPMC_INVALID && mpmc_push(queue, &item) == MPMC_INVALID);
  CHECK(mpmc_push_for(queue, &item, 1) == MPMC_INVALID);
  CHECK(mpmc_try_push_n(queue, &item, 1) == -MPMC_INVALID);
  CHECK(mpmc_try_pop(queue, &item) == MPMC_INVALID && mpmc_pop(queue, &item) == MPMC_INVALID);
  CHECK(mpmc_pop_for(queue, &item, 1) == MPMC_INVALID);
  CHECK(mpmc_try_pop_n(queue, &item, 1) == -MPMC_INVALID);
  CHECK(mpmc_size_approx(queue) == 0 && item == 1);
  mpmc_destroy(queue);
}

/* 0 parts: a number that the caller can read, and that is the same every time. */
static void the_library_picks_the_shards(void) {
  const mpmc_options options = kind_of(MPMC_KIND_SHARDED, 3, 8, 0);
  mpmc_queue* queue = create(&options);
  const uint32_t parts = mpmc_parts(queue);
  CHECK(parts >= 1 && parts <= 64);
  CHECK(mpmc_capacity(queue) == UINT64_C(4) * parts);
  mpmc_queue* again = create(&options);
  CHECK(mpmc_parts(again) == parts);
  mpmc_destroy(again);
  mpmc_destroy(queue);
}

/* Growth included: a push takes no memory, so it has nothing to report about it. */
static void errno_survives(uint32_t kind) {
  errno = 1234;
  const mpmc_options options = kind_of(kind, 2, 8, segments);
  mpmc_queue* queue = create(&options);
  mpmc_queue* in = open_producer(queue);
  mpmc_queue* out = open_consumer(queue);
  const uint64_t inside = push_until_full(in, 0);
  CHECK(mpmc_push_for(in, &inside, 1000 * 1000) == MPMC_TIMEOUT); /* long enough to sleep */
  uint64_t item;
  while (mpmc_try_pop(out, &item) == MPMC_OK) {
  }
  CHECK(mpmc_pop_for(out, &item, 1000 * 1000) == MPMC_TIMEOUT);
  mpmc_destroy(in);
  mpmc_destroy(out);
  mpmc_destroy(queue);
  CHECK(errno == 1234);
}

int main(void) {
  for (uint32_t kind = 0; kind < kinds; ++kind) {
    every_size(kind);
    every_shape(kind);
    errno_survives(kind);
  }
  elastic_grows_to_its_limit();
  elastic_bulk_calls_stay_in_a_segment();
  for (uint32_t flags = 0; flags < 4; ++flags) lock_free_holds_its_capacity(flags);
  sharded_fills_shard_by_shard();
  as_many_consumer_ends_as_parts_cover_all_shards();
  sharded_needs_ends();
  the_library_picks_the_shards();
  return 0;
}
