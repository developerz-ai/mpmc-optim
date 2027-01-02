/* What memory a queue takes and when, on Linux: a large lazy queue pays for its pages when they are
 * first used, nothing but mpmc_create and mpmc_open_* can be refused, and mpmc_create gets by on a
 * small stack. mincore tells which pages exist. */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <unistd.h>

#include "support.h"

enum { slots = 1024, parts = 64, element = 1024, segment_bytes = slots * (element + 8) };

static char* page_of(const mpmc_queue* queue) {
  const size_t page = (size_t)sysconf(_SC_PAGESIZE);
  return (char*)(uintptr_t)((uintptr_t)queue / page * page);
}

/* Pages of the queue that are in memory. The queue starts its block and is `bytes` long or more. */
static size_t resident_pages(const mpmc_queue* queue, size_t bytes) {
  static unsigned char present[1 << 16];
  const size_t page = (size_t)sysconf(_SC_PAGESIZE);
  char* const first = page_of(queue);
  const size_t pages = bytes / page;
  CHECK(pages <= sizeof present);
  CHECK(mincore(first, pages * page, present) == 0);
  size_t count = 0;
  for (size_t i = 0; i < pages; ++i) count += present[i] & 1u;
  return count;
}

static void push_some(mpmc_queue* queue, uint64_t count, uint64_t* next) {
  static uint64_t item[element / sizeof(uint64_t)];
  for (uint64_t i = 0; i < count; ++i, ++*next) {
    item[0] = *next;
    CHECK(mpmc_try_push(queue, item) == MPMC_OK);
  }
}
static void pop_some(mpmc_queue* queue, uint64_t count, uint64_t* next) {
  static uint64_t item[element / sizeof(uint64_t)];
  for (uint64_t i = 0; i < count; ++i, ++*next) {
    CHECK(mpmc_try_pop(queue, item) == MPMC_OK);
    CHECK(item[0] == *next);
  }
}

static void segments_are_paid_for_when_used(void) {
  const mpmc_options options = kind_of(MPMC_KIND_ELASTIC, slots, element, parts);
  mpmc_queue* queue = create(&options);
  const size_t all = (size_t)parts * segment_bytes;
  const size_t one = segment_bytes / (size_t)sysconf(_SC_PAGESIZE);
  const size_t created = resident_pages(queue, all);
  CHECK(created < parts / 2); /* the segment objects side by side: no slot of any segment */

  /* A backlog between one and two segments: 30 segments' worth of elements go through three. */
  uint64_t in = 0, out = 0;
  push_some(queue, slots + slots / 2, &in);
  for (int i = 0; i < 60; ++i) {
    push_some(queue, slots / 2, &in);
    pop_some(queue, slots / 2, &out);
  }
  const size_t steady = resident_pages(queue, all);
  CHECK(steady > one && steady < created + 4 * one);

  /* The spares stay untouched by pops, too: nothing but a burst brings them in. */
  pop_some(queue, in - out, &out);
  CHECK(resident_pages(queue, all) == steady);
  push_some(queue, parts * slots, &in);
  const size_t burst = resident_pages(queue, all);
  CHECK(burst > (parts - 1) * one);
  pop_some(queue, in - out, &out);
  CHECK(resident_pages(queue, all) == burst); /* and they stay */
  printf("pages: %zu created, %zu in steady use, %zu after a burst\n", created, steady, burst);
  mpmc_destroy(queue);
}

/* The first queue of a process is easy: glibc maps a block of this size. Once one was freed it takes
 * the next from the heap instead, and calloc then clears all of it. */
static void every_large_queue_is_lazy(void) {
  enum { rings = 8, elements = 512, bytes = rings * elements * element };
  for (int round = 0; round < 4; ++round) {
    for (uint32_t kind = 0; kind < kinds; ++kind) {
      const bool has_parts = kind == MPMC_KIND_ELASTIC || kind == MPMC_KIND_SHARDED;
      const mpmc_options options =
          kind_of(kind, has_parts ? elements : elements * rings, element, rings);
      mpmc_queue* queue = create(&options);
      CHECK(resident_pages(queue, bytes) < 16);
      mpmc_destroy(queue);
    }
  }
}

/* Prefaulted: every page of every segment is there before the first push. */
static void prefault_pays_for_all(void) {
  mpmc_options options = kind_of(MPMC_KIND_ELASTIC, slots / 8, element, parts / 8);
  options.memory = MPMC_MEMORY_PREFAULT;
  mpmc_queue* queue = create(&options);
  const size_t all = (size_t)(parts / 8) * (segment_bytes / 8);
  CHECK(resident_pages(queue, all) == all / (size_t)sysconf(_SC_PAGESIZE));
  mpmc_destroy(queue);
}

/* Uses up what malloc still has, once the address space may not grow. */
static void leave_no_memory(void) {
  const struct rlimit none = {0, RLIM_INFINITY};
  CHECK(setrlimit(RLIMIT_AS, &none) == 0);
  /* Every small size and not only powers of two: musl keeps free blocks of each size class apart. */
  for (size_t size = (size_t)1 << 20; size >= 16; size -= size > 4096 ? size / 2 : 16) {
    /* Lost on purpose. volatile: a compiler may drop a malloc that nobody reads. */
    void* volatile lost;
    do lost = malloc(size);
    while (lost != NULL);
  }
}

/* Without a byte to be had, every queue that exists works up to its last element. Prefaulted, because
 * that is a mapping of its own: whether it was freed in the end can be asked. */
static void nothing_is_allocated_after_create(void) {
  mpmc_queue *queue[kinds], *in[kinds], *out[kinds];
  for (uint32_t kind = 0; kind < kinds; ++kind) {
    mpmc_options options = kind_of(kind, 1024, 8, 16);
    options.memory = MPMC_MEMORY_PREFAULT;
    queue[kind] = create(&options);
    in[kind] = open_producer(queue[kind]);
    out[kind] = open_consumer(queue[kind]);
  }
  struct rlimit before;
  CHECK(getrlimit(RLIMIT_AS, &before) == 0);
  leave_no_memory();

  errno = 1234;
  for (uint32_t kind = 0; kind < kinds; ++kind) {
    mpmc_options options = kind_of(kind, 1024, 8, 16);
    mpmc_queue* refused;
    for (uint32_t memory = MPMC_MEMORY_LAZY; memory <= MPMC_MEMORY_HUGE; ++memory) {
      options.memory = memory;
      refused = queue[kind]; /* not NULL, to see that failure clears it */
      CHECK(mpmc_create(&options, &refused) == MPMC_NO_MEMORY && refused == NULL);
    }
    refused = queue[kind];
    CHECK(mpmc_open_producer(queue[kind], &refused) == MPMC_NO_MEMORY && refused == NULL);
    refused = queue[kind];
    CHECK(mpmc_open_consumer(queue[kind], &refused) == MPMC_NO_MEMORY && refused == NULL);

    uint64_t pushed = 0;
    mpmc_status status;
    while ((status = mpmc_try_push(in[kind], &pushed)) == MPMC_OK) ++pushed;
    CHECK(status == MPMC_FULL);
    /* All of it, but for a sharded queue: there one end fills one shard. */
    CHECK(pushed == (kind == MPMC_KIND_SHARDED ? 1024 : mpmc_capacity(queue[kind])));
    CHECK(mpmc_push_for(in[kind], &pushed, 1000) == MPMC_TIMEOUT);
    for (uint64_t item, popped = 0; popped < pushed; ++popped) {
      CHECK(mpmc_pop(out[kind], &item) == MPMC_OK && item == popped);
    }
  }
  CHECK(errno == 1234);

  CHECK(setrlimit(RLIMIT_AS, &before) == 0);
  for (uint32_t kind = 0; kind < kinds; ++kind) {
    char* const block = page_of(queue[kind]);
    unsigned char present;
    mpmc_destroy(queue[kind]);
    mpmc_destroy(in[kind]);
    CHECK(mincore(block, 1, &present) == 0); /* one end still holds it */
    mpmc_destroy(out[kind]); /* the last one: a refused open has not counted as a holder */
    CHECK(mincore(block, 1, &present) == -1 && errno == ENOMEM);
  }
}

static void* create_and_use(void* argument) {
  const mpmc_options* options = argument;
  mpmc_queue* queue = create(options);
  mpmc_queue* in = open_producer(queue);
  mpmc_queue* out = open_consumer(queue);
  static char item[element];
  CHECK(mpmc_push(in, item) == MPMC_OK && mpmc_pop(out, item) == MPMC_OK);
  CHECK(mpmc_pop_for(out, item, 1000 * 1000) == MPMC_TIMEOUT);
  mpmc_destroy(in);
  mpmc_destroy(out);
  mpmc_destroy(queue);
  return NULL;
}

/* Of a thread that runs create_and_use, its own descriptor and thread-local storage included. */
static size_t stack_used(mpmc_options options) {
  static _Alignas(64) unsigned char stack[1 << 20];
  memset(stack, 0xa5, sizeof stack);
  pthread_attr_t attributes;
  pthread_t thread;
  CHECK(pthread_attr_init(&attributes) == 0);
  CHECK(pthread_attr_setstack(&attributes, stack, sizeof stack) == 0);
  CHECK(pthread_create(&thread, &attributes, create_and_use, &options) == 0);
  CHECK(pthread_join(thread, NULL) == 0);
  CHECK(pthread_attr_destroy(&attributes) == 0);
  size_t untouched = 0;
  while (stack[untouched] == 0xa5) ++untouched;
  return sizeof stack - untouched;
}

/* Threads with 64 KiB of stack exist. The library's choice of shards reads files, the largest user. */
static void a_small_stack_is_enough(void) {
  for (uint32_t kind = 0; kind < kinds; ++kind) {
    const size_t stated = stack_used(kind_of(kind, 16, element, 2));
    printf("kind %u: %zu bytes of stack\n", (unsigned)kind, stated);
    CHECK(stated < 24 * 1024);
  }
  const size_t picked = stack_used(kind_of(MPMC_KIND_SHARDED, 16, element, 0));
  printf("parts picked by the library: %zu bytes of stack\n", picked);
  CHECK(picked < 24 * 1024);
}

int main(void) {
  /* Where the system backs everything with huge pages, one touch brings in 2 MiB. */
  CHECK(prctl(PR_SET_THP_DISABLE, 1, 0, 0, 0) == 0);
  a_small_stack_is_enough();
  segments_are_paid_for_when_used();
  every_large_queue_is_lazy();
  prefault_pays_for_all();
  nothing_is_allocated_after_create();
  return 0;
}
