/* Another version of the C library, as far as the dynamic linker can tell: the same names, and an
 * abort for whoever is bound to them by mistake. */
#include <mpmc/mpmc.h>
#include <stdio.h>
#include <stdlib.h>

/* Tells the program that it is linked to this one. */
uint32_t mpmc_abi_version(void) { return 0; }

#define DECOY(result, name, ...)                    \
  result name(__VA_ARGS__) {                        \
    fputs(#name " of the other library\n", stderr); \
    abort();                                        \
  }
DECOY(mpmc_status, mpmc_create, const mpmc_options* a, mpmc_queue** b)
DECOY(const char*, mpmc_options_problem, const mpmc_options* a)
DECOY(void, mpmc_destroy, mpmc_queue* a)
DECOY(mpmc_status, mpmc_open_producer, mpmc_queue* a, mpmc_queue** b)
DECOY(mpmc_status, mpmc_open_consumer, mpmc_queue* a, mpmc_queue** b)
DECOY(mpmc_status, mpmc_try_push, mpmc_queue* a, const void* b)
DECOY(mpmc_status, mpmc_try_pop, mpmc_queue* a, void* b)
DECOY(mpmc_status, mpmc_push, mpmc_queue* a, const void* b)
DECOY(mpmc_status, mpmc_pop, mpmc_queue* a, void* b)
DECOY(mpmc_status, mpmc_push_for, mpmc_queue* a, const void* b, uint64_t c)
DECOY(mpmc_status, mpmc_pop_for, mpmc_queue* a, void* b, uint64_t c)
DECOY(int64_t, mpmc_try_push_n, mpmc_queue* a, const void* b, uint64_t c)
DECOY(int64_t, mpmc_try_pop_n, mpmc_queue* a, void* b, uint64_t c)
DECOY(int64_t, mpmc_push_n, mpmc_queue* a, const void* b, uint64_t c)
DECOY(int64_t, mpmc_pop_n, mpmc_queue* a, void* b, uint64_t c)
DECOY(int64_t, mpmc_push_n_for, mpmc_queue* a, const void* b, uint64_t c, uint64_t d)
DECOY(int64_t, mpmc_pop_n_for, mpmc_queue* a, void* b, uint64_t c, uint64_t d)
DECOY(mpmc_status, mpmc_close, mpmc_queue* a)
DECOY(int32_t, mpmc_is_closed, const mpmc_queue* a)
DECOY(uint64_t, mpmc_capacity, const mpmc_queue* a)
DECOY(uint32_t, mpmc_parts, const mpmc_queue* a)
DECOY(uint64_t, mpmc_size_approx, const mpmc_queue* a)
DECOY(uint32_t, mpmc_element_size, const mpmc_queue* a)
DECOY(const char*, mpmc_status_string, mpmc_status a)
DECOY(const char*, mpmc_version, void)
