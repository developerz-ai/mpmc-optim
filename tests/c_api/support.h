/* What the C tests share. */
#ifndef MPMC_TESTS_C_API_SUPPORT_H
#define MPMC_TESTS_C_API_SUPPORT_H

#include <mpmc/mpmc.h>
#include <stdio.h>
#include <stdlib.h>

#define CHECK(condition)                                                            \
  do {                                                                              \
    if (!(condition)) {                                                             \
      fprintf(stderr, "%s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #condition); \
      exit(1);                                                                      \
    }                                                                               \
  } while (0)

static inline mpmc_options options_of(uint64_t capacity, uint32_t element_size) {
  mpmc_options options = MPMC_OPTIONS_INIT;
  options.capacity = capacity;
  options.element_size = element_size;
  return options;
}

enum { kinds = 4 };

/* A small queue of any kind: `parts` rings of `capacity` where the kind has parts. */
static inline mpmc_options kind_of(uint32_t kind, uint64_t capacity, uint32_t element_size,
                                   uint32_t parts) {
  mpmc_options options = options_of(capacity, element_size);
  options.kind = kind;
  options.parts = kind == MPMC_KIND_ELASTIC || kind == MPMC_KIND_SHARDED ? parts : 0;
  return options;
}

static inline mpmc_queue* open_producer(mpmc_queue* queue) {
  mpmc_queue* end = NULL;
  CHECK(mpmc_open_producer(queue, &end) == MPMC_OK);
  CHECK(end != NULL && end != queue);
  return end;
}
static inline mpmc_queue* open_consumer(mpmc_queue* queue) {
  mpmc_queue* end = NULL;
  CHECK(mpmc_open_consumer(queue, &end) == MPMC_OK);
  CHECK(end != NULL && end != queue);
  return end;
}

static inline mpmc_queue* create(const mpmc_options* options) {
  mpmc_queue* queue = NULL;
  CHECK(mpmc_create(options, &queue) == MPMC_OK);
  CHECK(queue != NULL);
  return queue;
}

#endif
