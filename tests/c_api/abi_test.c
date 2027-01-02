/* The ABI, version by version, written out a second time. A line here that stops compiling is a broken promise to
 * every program that is already linked: change mpmc.h back, not this file. Additions are new lines. */
#include <stddef.h>
#include <string.h>

#include "support.h"

#define PIN(condition) _Static_assert(condition, "the ABI of mpmc.h changed")

PIN(MPMC_OK == 0);
PIN(MPMC_FULL == 1);
PIN(MPMC_EMPTY == 2);
PIN(MPMC_CLOSED == 3);
PIN(MPMC_TIMEOUT == 4);
PIN(MPMC_INVALID == 5);
PIN(MPMC_NO_MEMORY == 6);
PIN(MPMC_SINGLE_PRODUCER == 1);
PIN(MPMC_SINGLE_CONSUMER == 2);
PIN(MPMC_WAIT_SLEEP == 0);
PIN(MPMC_WAIT_SPIN == 1);
PIN(MPMC_MEMORY_LAZY == 0);
PIN(MPMC_MEMORY_PREFAULT == 1);
PIN(MPMC_MEMORY_HUGE == 2);
PIN(MPMC_FOREVER == UINT64_MAX);
PIN(MPMC_ELEMENT_SIZE_MAX >= 1024);
/* Version 2. */
PIN(MPMC_ABI_VERSION >= 2);
PIN(MPMC_KIND_BOUNDED == 0);
PIN(MPMC_KIND_LOCK_FREE == 1);
PIN(MPMC_KIND_ELASTIC == 2);
PIN(MPMC_KIND_SHARDED == 3);
PIN(MPMC_PARTS_MAX >= 4096);
/* Version 3. */
PIN(MPMC_ABI_VERSION >= 3);

PIN(_Generic((mpmc_status)0, int32_t: 1, default: 0));
PIN(sizeof(mpmc_options) >= 40);
PIN(_Alignof(mpmc_options) == _Alignof(uint64_t));

#define PIN_FIELD(name, type, offset)            \
  PIN(offsetof(mpmc_options, name) == (offset)); \
  PIN(_Generic(((mpmc_options*)0)->name, type: 1, default: 0))
PIN_FIELD(struct_size, uint32_t, 0);
PIN_FIELD(flags, uint32_t, 4);
PIN_FIELD(capacity, uint64_t, 8);
PIN_FIELD(element_size, uint32_t, 16);
PIN_FIELD(wait, uint32_t, 20);
PIN_FIELD(memory, uint32_t, 24);
PIN_FIELD(reserved, uint32_t, 28);
PIN_FIELD(kind, uint32_t, 32);
PIN_FIELD(parts, uint32_t, 36);

/* Each initialiser needs a warning-free conversion, so a changed signature does not compile. */
static const struct {
  mpmc_status (*create)(const mpmc_options*, mpmc_queue**);
  void (*destroy)(mpmc_queue*);
  mpmc_status (*try_push)(mpmc_queue*, const void*);
  mpmc_status (*try_pop)(mpmc_queue*, void*);
  mpmc_status (*push)(mpmc_queue*, const void*);
  mpmc_status (*pop)(mpmc_queue*, void*);
  mpmc_status (*push_for)(mpmc_queue*, const void*, uint64_t);
  mpmc_status (*pop_for)(mpmc_queue*, void*, uint64_t);
  int64_t (*try_push_n)(mpmc_queue*, const void*, uint64_t);
  int64_t (*try_pop_n)(mpmc_queue*, void*, uint64_t);
  mpmc_status (*close)(mpmc_queue*);
  int32_t (*is_closed)(const mpmc_queue*);
  uint64_t (*capacity)(const mpmc_queue*);
  uint64_t (*size_approx)(const mpmc_queue*);
  uint32_t (*element_size)(const mpmc_queue*);
  const char* (*status_string)(mpmc_status);
  const char* (*version)(void);
  uint32_t (*abi_version)(void);
  mpmc_status (*open_producer)(mpmc_queue*, mpmc_queue**);
  mpmc_status (*open_consumer)(mpmc_queue*, mpmc_queue**);
  uint32_t (*parts)(const mpmc_queue*);
  int64_t (*push_n)(mpmc_queue*, const void*, uint64_t);
  int64_t (*pop_n)(mpmc_queue*, void*, uint64_t);
  int64_t (*push_n_for)(mpmc_queue*, const void*, uint64_t, uint64_t);
  int64_t (*pop_n_for)(mpmc_queue*, void*, uint64_t, uint64_t);
  const char* (*options_problem)(const mpmc_options*);
} functions = {
    mpmc_create,        mpmc_destroy,
    mpmc_try_push,      mpmc_try_pop,
    mpmc_push,          mpmc_pop,
    mpmc_push_for,      mpmc_pop_for,
    mpmc_try_push_n,    mpmc_try_pop_n,
    mpmc_close,         mpmc_is_closed,
    mpmc_capacity,      mpmc_size_approx,
    mpmc_element_size,  mpmc_status_string,
    mpmc_version,       mpmc_abi_version,
    mpmc_open_producer, mpmc_open_consumer,
    mpmc_parts,         mpmc_push_n,
    mpmc_pop_n,         mpmc_push_n_for,
    mpmc_pop_n_for,     mpmc_options_problem,
};

int main(void) {
  CHECK(functions.abi_version() == MPMC_ABI_VERSION);
  CHECK(strcmp(functions.version(), EXPECT_VERSION) == 0);

  CHECK(strcmp(functions.status_string(MPMC_OK), "ok") == 0);
  for (mpmc_status s = MPMC_OK; s <= MPMC_NO_MEMORY; ++s) {
    CHECK(strcmp(functions.status_string(s), "unknown") != 0);
    CHECK(strcmp(functions.status_string(-s), functions.status_string(s)) == 0);
  }
  CHECK(strcmp(functions.status_string(-MPMC_FULL), "full") == 0);
  CHECK(strcmp(functions.status_string(INT32_MIN), "unknown") == 0);
  CHECK(strcmp(functions.status_string(MPMC_NO_MEMORY + 1), "unknown") == 0);
  return 0;
}
