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

static inline mpmc_queue* create(const mpmc_options* options) {
  mpmc_queue* queue = NULL;
  CHECK(mpmc_create(options, &queue) == MPMC_OK);
  CHECK(queue != NULL);
  return queue;
}

#endif
