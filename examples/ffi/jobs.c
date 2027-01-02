/* Jobs from one thread, worked off by two others.
 *   cc jobs.c -I<prefix>/include <prefix>/lib/libmpmc.a -pthread */
#include <mpmc/mpmc.h>

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

typedef struct job {
  uint32_t id;
  double amount;
} job;

typedef struct worker {
  pthread_t thread;
  mpmc_queue* queue;
  double total;
} worker;

static void* work(void* argument) {
  worker* self = argument;
  job next;
  /* Waits for a job. The loop ends when the queue is closed and every job has been taken. */
  while (mpmc_pop(self->queue, &next) == MPMC_OK) self->total += next.amount;
  return NULL;
}

int main(void) {
  mpmc_options options = MPMC_OPTIONS_INIT;
  options.capacity = 1024;
  options.element_size = sizeof(job); /* copied in and out: no pointers to keep alive */

  mpmc_queue* queue;
  if (mpmc_create(&options, &queue) != MPMC_OK) {
    const char* problem = mpmc_options_problem(&options);
    fprintf(stderr, "mpmc_create: %s\n", problem != NULL ? problem : "no memory");
    return 1;
  }

  worker workers[2] = {{.queue = queue}, {.queue = queue}};
  for (int i = 0; i < 2; ++i) {
    if (pthread_create(&workers[i].thread, NULL, work, &workers[i]) != 0) return 1;
  }

  for (uint32_t id = 1; id <= 1000; ++id) {
    const job next = {id, 0.5};
    mpmc_push(queue, &next); /* waits while the queue is full */
  }
  mpmc_close(queue);

  for (int i = 0; i < 2; ++i) pthread_join(workers[i].thread, NULL);
  mpmc_destroy(queue); /* only after the last thread is done with it */
  printf("%.1f\n", workers[0].total + workers[1].total);
  return 0;
}
