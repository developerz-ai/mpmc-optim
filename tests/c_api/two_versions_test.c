/* Two versions of the library in one process: two_versions_test <shared library>. The program is
 * linked to one, here decoy.c, and loads the other the way ctypes, Bun and plugin hosts do. A function
 * of the loaded library that calls another by its exported name lands in the first. */
#define _GNU_SOURCE /* dlvsym */
#include <dlfcn.h>
#include <string.h>

#include "support.h"

/* What version 1.0 of the library has. Frozen: a program linked to it asks for these names under this
 * version, so they stay there for good. Later functions are a list of their own. */
#define FUNCTIONS(X)                                                                           \
  X(mpmc_create)                                                                               \
  X(mpmc_destroy) X(mpmc_open_producer) X(mpmc_open_consumer) X(mpmc_try_push) X(mpmc_try_pop) \
      X(mpmc_push) X(mpmc_pop) X(mpmc_push_for) X(mpmc_pop_for) X(mpmc_try_push_n)             \
          X(mpmc_try_pop_n) X(mpmc_push_n) X(mpmc_pop_n) X(mpmc_push_n_for) X(mpmc_pop_n_for)  \
              X(mpmc_close) X(mpmc_is_closed) X(mpmc_capacity) X(mpmc_parts)                   \
                  X(mpmc_size_approx) X(mpmc_element_size) X(mpmc_status_string)               \
                      X(mpmc_version) X(mpmc_abi_version)

/* What 1.2 added. Frozen too, once 1.2 is released. */
#define FUNCTIONS_1_2(X) X(mpmc_options_problem)

#define MEMBER(name) __typeof__(&name) name;
static struct {
  FUNCTIONS(MEMBER)
  FUNCTIONS_1_2(MEMBER)
} loaded;

static void* find(void* library, const char* name, const char* version) {
#if defined(__GLIBC__)
  return dlvsym(library, name, version);
#else
  (void)version;
  return dlsym(library, name);
#endif
}

static void load(const char* path) {
  void* const library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  if (library == NULL) fprintf(stderr, "%s\n", dlerror());
  CHECK(library != NULL);
#define LOAD(name, version)                                          \
  do {                                                               \
    void* const address = find(library, #name, version);             \
    CHECK(address != NULL && address != dlsym(RTLD_DEFAULT, #name)); \
    memcpy(&loaded.name, &address, sizeof address);                  \
  } while (0);
#define LOAD_1_0(name) LOAD(name, "MPMC_1.0")
#define LOAD_1_2(name) LOAD(name, "MPMC_1.2")
  FUNCTIONS(LOAD_1_0)
  FUNCTIONS_1_2(LOAD_1_2)
}

static void every_function(uint32_t kind) {
  const mpmc_options options = kind_of(kind, 4, 8, 2);
  mpmc_queue *queue, *in, *out;
  CHECK(loaded.mpmc_create(&options, &queue) == MPMC_OK);
  CHECK(loaded.mpmc_open_producer(queue, &in) == MPMC_OK);
  CHECK(loaded.mpmc_open_consumer(queue, &out) == MPMC_OK);
  uint64_t item = 1, got = 0;
  CHECK(loaded.mpmc_push(in, &item) == MPMC_OK && loaded.mpmc_size_approx(queue) == 1);
  CHECK(loaded.mpmc_pop(out, &got) == MPMC_OK && got == 1);
  item = 2;
  CHECK(loaded.mpmc_try_push(in, &item) == MPMC_OK);
  CHECK(loaded.mpmc_try_pop(out, &got) == MPMC_OK && got == 2);
  item = 3;
  CHECK(loaded.mpmc_push_for(in, &item, 1000) == MPMC_OK);
  CHECK(loaded.mpmc_pop_for(out, &got, 1000) == MPMC_OK && got == 3);
  CHECK(loaded.mpmc_pop_for(out, &got, 1000) == MPMC_TIMEOUT);
  item = 4;
  CHECK(loaded.mpmc_try_push_n(in, &item, 1) == 1);
  CHECK(loaded.mpmc_try_pop_n(out, &got, 1) == 1 && got == 4);
  CHECK(loaded.mpmc_try_pop_n(out, &got, 1) == -MPMC_EMPTY); /* it asks the single call why */
  CHECK(loaded.mpmc_push_n(in, &item, 1) == 1 && loaded.mpmc_pop_n(out, &got, 1) == 1);
  CHECK(loaded.mpmc_push_n_for(in, &item, 1, 1000) == 1);
  CHECK(loaded.mpmc_pop_n_for(out, &got, 1, 1000) == 1);
  CHECK(loaded.mpmc_pop_n_for(out, &got, 1, 1000) == -MPMC_TIMEOUT);
  CHECK(loaded.mpmc_element_size(in) == 8);
  CHECK(loaded.mpmc_capacity(in) == UINT64_C(4) * loaded.mpmc_parts(in));
  CHECK(loaded.mpmc_close(in) == MPMC_OK && loaded.mpmc_is_closed(queue) == 1);
  CHECK(loaded.mpmc_push(in, &item) == MPMC_CLOSED && loaded.mpmc_pop(out, &got) == MPMC_CLOSED);
  CHECK(loaded.mpmc_try_push_n(in, &item, 1) == -MPMC_CLOSED);
  loaded.mpmc_destroy(queue);
  loaded.mpmc_destroy(in);
  loaded.mpmc_destroy(out);
}

int main(int count, char** arguments) {
  CHECK(count == 2);
  CHECK(mpmc_abi_version() == 0); /* the decoy */
  load(arguments[1]);
  CHECK(loaded.mpmc_abi_version() == MPMC_ABI_VERSION);
  CHECK(strcmp(loaded.mpmc_status_string(MPMC_OK), "ok") == 0);
  CHECK(loaded.mpmc_version()[0] != '\0');
  const mpmc_options unset = MPMC_OPTIONS_INIT;
  CHECK(strstr(loaded.mpmc_options_problem(&unset), "capacity") != NULL);
  for (uint32_t kind = 0; kind < kinds; ++kind) every_function(kind);
  return 0;
}
