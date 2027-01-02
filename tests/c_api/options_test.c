/* mpmc_create: every way to be wrong, both directions of struct versioning, and every option that
 * has to work. */
#include <errno.h>
#include <string.h>

#include "support.h"

/* The sanitizers' allocators abort on absurd sizes unless told to fail like malloc does. */
const char* __asan_default_options(void);
const char* __asan_default_options(void) { return "allocator_may_return_null=1"; }
const char* __tsan_default_options(void);
const char* __tsan_default_options(void) { return "allocator_may_return_null=1"; }

/* mpmc_options_problem has a text for exactly what mpmc_create refuses, in every test here. */
static mpmc_status try_create(const void* options) {
  mpmc_queue* queue = (mpmc_queue*)&queue; /* not NULL, to see that failure clears it */
  const mpmc_status status = mpmc_create((const mpmc_options*)options, &queue);
  CHECK((status == MPMC_OK) == (queue != NULL));
  CHECK((status == MPMC_INVALID) == (mpmc_options_problem((const mpmc_options*)options) != NULL));
  mpmc_destroy(queue);
  return status;
}

static int starts_with(const char* text, const char* start) {
  return text != NULL && strncmp(text, start, strlen(start)) == 0;
}

static void arguments_are_checked(void) {
  mpmc_options good = options_of(8, 12);
  CHECK(try_create(&good) == MPMC_OK);
  CHECK(mpmc_create(&good, NULL) == MPMC_INVALID);
  CHECK(try_create(NULL) == MPMC_INVALID);

#define REJECTED(field, value, expected)                            \
  do {                                                              \
    mpmc_options bad = good;                                        \
    bad.field = (value);                                            \
    CHECK(try_create(&bad) == (expected));                          \
    CHECK(starts_with(mpmc_options_problem(&bad), #field " must")); \
  } while (0)
  REJECTED(struct_size, 0, MPMC_INVALID);
  REJECTED(struct_size, 31, MPMC_INVALID);
  REJECTED(struct_size, UINT32_MAX, MPMC_INVALID);
  REJECTED(flags, 4, MPMC_INVALID);
  REJECTED(flags, UINT32_C(1) << 31, MPMC_INVALID);
  REJECTED(capacity, 0, MPMC_INVALID);
  REJECTED(element_size, 0, MPMC_INVALID);
  REJECTED(element_size, MPMC_ELEMENT_SIZE_MAX + 1, MPMC_INVALID);
  REJECTED(element_size, UINT32_MAX, MPMC_INVALID);
  REJECTED(wait, 2, MPMC_INVALID);
  REJECTED(memory, 3, MPMC_INVALID);
  REJECTED(reserved, 1, MPMC_INVALID);
  REJECTED(kind, 4, MPMC_INVALID);
  REJECTED(kind, UINT32_MAX, MPMC_INVALID);
  REJECTED(parts, 1, MPMC_INVALID); /* a bounded queue has none to count */

  good.kind = MPMC_KIND_LOCK_FREE;
  CHECK(try_create(&good) == MPMC_OK);
  REJECTED(parts, 1, MPMC_INVALID);

  good.kind = MPMC_KIND_ELASTIC;
  CHECK(try_create(&good) == MPMC_INVALID); /* the limit has no default */
  good.parts = MPMC_PARTS_MAX;
  CHECK(try_create(&good) == MPMC_OK);
  REJECTED(parts, MPMC_PARTS_MAX + 1, MPMC_INVALID);
  REJECTED(parts, UINT32_MAX, MPMC_INVALID);

  good.kind = MPMC_KIND_SHARDED;
  CHECK(try_create(&good) == MPMC_OK);
  REJECTED(parts, MPMC_PARTS_MAX + 1, MPMC_INVALID);
  REJECTED(flags, MPMC_SINGLE_PRODUCER, MPMC_INVALID);
  REJECTED(flags, MPMC_SINGLE_CONSUMER, MPMC_INVALID);
  REJECTED(flags, MPMC_SINGLE_PRODUCER | MPMC_SINGLE_CONSUMER, MPMC_INVALID);
  good.flags = 4; /* the first text already has to name the one value that this kind takes */
  CHECK(starts_with(mpmc_options_problem(&good), "flags must be 0 for"));
#undef REJECTED
}

/* Sets the field that the text blames to a value that is always fine. */
static void repair(mpmc_options* options, const char* problem) {
#define REPAIR(field, value) \
  if (starts_with(problem, #field " must")) options->field = (value)
  REPAIR(struct_size, sizeof *options);
  REPAIR(flags, 0);
  REPAIR(capacity, 1);
  REPAIR(element_size, 8);
  REPAIR(wait, MPMC_WAIT_SLEEP);
  REPAIR(memory, MPMC_MEMORY_LAZY);
  REPAIR(reserved, 0);
  REPAIR(kind, MPMC_KIND_BOUNDED);
  REPAIR(parts, options->kind == MPMC_KIND_ELASTIC ? 1 : 0);
  /* A struct of 36 bytes ends before its parts. */
  if (starts_with(problem, "parts must")) options->struct_size = sizeof *options;
#undef REPAIR
}

/* Good and bad values of every field in every combination. The texts agree with mpmc_create, and who
 * does what they say, one after the other, gets a queue: none blames a field that is fine. */
static void every_refusal_says_what_to_change(void) {
  static const uint32_t struct_sizes[] = {0, 32, 36, sizeof(mpmc_options)};
  static const uint32_t element_sizes[] = {0, 12, MPMC_ELEMENT_SIZE_MAX + 1};
  static const uint32_t parts[] = {0, 1, 3, MPMC_PARTS_MAX + 1};
  enum { fields = 9 };
  static const uint32_t choices[fields] = {4, 5, 2, 3, 3, 3, 2, 5, 4};
  uint32_t at[fields] = {0};
  uint32_t refused = 0, accepted = 0;
  for (;;) {
    mpmc_options options = MPMC_OPTIONS_INIT;
    options.struct_size = struct_sizes[at[0]];
    options.flags = at[1];
    options.capacity = at[2];
    options.element_size = element_sizes[at[3]];
    options.wait = at[4];
    options.memory = at[5] == 2 ? MPMC_MEMORY_HUGE + 1 : at[5]; /* not 2 MiB for each queue */
    options.reserved = at[6];
    options.kind = at[7];
    options.parts = parts[at[8]];
    *(try_create(&options) == MPMC_OK ? &accepted : &refused) += 1;
    const char* problem;
    for (int repairs = 0; (problem = mpmc_options_problem(&options)) != NULL; ++repairs) {
      CHECK(repairs < fields);
      const mpmc_options before = options;
      repair(&options, problem);
      CHECK(memcmp(&before, &options, sizeof options) != 0);
    }
    int field = 0;
    while (field < fields && ++at[field] == choices[field]) at[field++] = 0;
    if (field == fields) break;
  }
  CHECK(accepted > 100 && refused > accepted);
}

/* Every power of two, and its neighbours, up to 2^64 - 1: memory that cannot exist is an answer and
 * neither a crash nor an overflow into a small queue. */
static void impossible_capacities_are_no_memory(void) {
  static const uint32_t sizes[] = {1, 8, 1024};
  for (size_t s = 0; s < 3; ++s) {
    for (uint32_t flags = 0; flags < 4; ++flags) {
      for (uint32_t memory = MPMC_MEMORY_LAZY; memory <= MPMC_MEMORY_HUGE; ++memory) {
        for (int bit = 50; bit < 64; ++bit) {
          mpmc_options options = options_of(UINT64_C(1) << bit, sizes[s]);
          options.flags = flags;
          options.memory = memory;
          errno = 1234;
          CHECK(try_create(&options) == MPMC_NO_MEMORY);
          options.capacity += options.capacity - 1;
          CHECK(try_create(&options) == MPMC_NO_MEMORY);
          CHECK(errno == 1234);
        }
      }
    }
  }
  /* capacity * parts wraps to a small number: 2^52 * 2^12. */
  for (uint32_t kind = MPMC_KIND_ELASTIC; kind <= MPMC_KIND_SHARDED; ++kind) {
    for (int bit = 45; bit < 64; ++bit) {
      const mpmc_options options = kind_of(kind, UINT64_C(1) << bit, 1, MPMC_PARTS_MAX);
      CHECK(try_create(&options) == MPMC_NO_MEMORY);
    }
  }
}

/* A caller compiled against a later mpmc.h, whose struct has fields this library does not know. */
static void a_newer_caller_is_served_or_refused(void) {
  struct {
    mpmc_options known;
    uint64_t added[2];
  } newer = {options_of(8, 8), {0, 0}};
  newer.known.struct_size = sizeof newer;
  CHECK(try_create(&newer) == MPMC_OK);
  newer.added[1] = UINT64_C(1) << 63; /* the very last byte */
  CHECK(try_create(&newer) == MPMC_INVALID);
  CHECK(starts_with(mpmc_options_problem(&newer.known), "struct_size covers"));
  newer.known.struct_size = sizeof newer.known;
  CHECK(try_create(&newer) == MPMC_OK);
}

/* A caller compiled against version 1: its 32 bytes are all there is to read. On the heap, exactly
 * as long and misaligned by its host language, so that a sanitizer sees any other access. */
static void a_version_1_caller_is_served(void) {
  mpmc_options options = options_of(5, 3);
  options.struct_size = 32;
  char* exact = malloc(33);
  CHECK(exact != NULL);
  memcpy(exact + 1, &options, 32);
  mpmc_queue* queue = NULL;
  CHECK(mpmc_create((const mpmc_options*)(const void*)(exact + 1), &queue) == MPMC_OK);
  CHECK(mpmc_capacity(queue) == 8);
  CHECK(mpmc_element_size(queue) == 3);
  CHECK(mpmc_parts(queue) == 1);
  mpmc_destroy(queue);

  /* Nor is what lies behind the 32 bytes taken for a kind: here a caller lies about its size. */
  options.kind = MPMC_KIND_ELASTIC;
  options.parts = 7;
  queue = create(&options);
  CHECK(mpmc_parts(queue) == 1);
  mpmc_destroy(queue);
  free(exact);
}

/* Each length between two versions is one field more, and the rest is 0. */
static void a_struct_that_ends_in_the_middle_is_served(void) {
  mpmc_options options = kind_of(MPMC_KIND_SHARDED, 4, 8, 3);
  options.struct_size = 36; /* the kind, without the parts: the library picks */
  mpmc_queue* queue = create(&options);
  CHECK(mpmc_parts(queue) >= 1 && mpmc_parts(queue) <= 64);
  CHECK(mpmc_capacity(queue) == UINT64_C(4) * mpmc_parts(queue));
  mpmc_destroy(queue);
}

static void every_combination_works(void) {
  for (uint32_t flags = 0; flags < 4; ++flags) {
    for (uint32_t wait = MPMC_WAIT_SLEEP; wait <= MPMC_WAIT_SPIN; ++wait) {
      for (uint32_t memory = MPMC_MEMORY_LAZY; memory <= MPMC_MEMORY_HUGE; ++memory) {
        mpmc_options options = options_of(100, 8);
        options.flags = flags;
        options.wait = wait;
        options.memory = memory;
        mpmc_queue* queue = create(&options);
        CHECK(mpmc_capacity(queue) == 128);
        uint64_t in = 0;
        while (mpmc_try_push(queue, &in) == MPMC_OK) ++in;
        CHECK(in == 128);
        for (uint64_t out = 0, i = 0; i < in; ++i) {
          CHECK(mpmc_pop(queue, &out) == MPMC_OK);
          CHECK(out == i);
        }
        CHECK(mpmc_push(queue, &in) == MPMC_OK); /* destroyed with an element inside */
        mpmc_destroy(queue);
      }
    }
  }
}

int main(void) {
  arguments_are_checked();
  every_refusal_says_what_to_change();
  impossible_capacities_are_no_memory();
  a_newer_caller_is_served_or_refused();
  a_version_1_caller_is_served();
  a_struct_that_ends_in_the_middle_is_served();
  every_combination_works();
  mpmc_destroy(NULL);
  return 0;
}
