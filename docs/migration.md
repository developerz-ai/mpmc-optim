# 🚚 From 0.2 to 1.0

**Check the first table by hand: old code still compiles and does something else.** Everything else fails to build and says where. Rebuild everything: no binary from 0.2 links or loads with 1.0. From 1.0 on: [stability.md](stability.md).

## Silent changes

| 0.2 | 1.0 | Do |
|---|---|---|
| `sharded_queue<T> q(shards, min_shard_capacity)` | `q(min_shard_capacity, shards)`. **Both are integers: `q(4, 1024)` now means 1,024 shards of 4 slots** | Swap the two arguments in every call. With `static_capacity<N>` nothing changes: `q(shards)` |
| `q.try_push_bulk(vec)` or `(span)` moved out of the elements | It **copies** | To move: `q.try_push_bulk(std::make_move_iterator(vec.begin()), vec.size())`. A type that cannot be copied, or whose copy may throw (`std::string`), does not compile until you do |
| `if (q.try_push_bulk(...))`, `!q.try_pop_bulk(...)`: "moved something" | `why == ok`. Differs only when 0 elements were asked for: that is `ok` | Test `.count` if 0 can be asked for |
| `counters`: `full` and `empty` counted single operations | A refused bulk call counts too | Adjust what reads them |
| Default layout: the index remap (`policy::compact`) | `contiguous` ([why](idea/09-cache-friendly-allocation.md#which-layout-is-the-default)) | Speed only. The old layout is `policy::interleaved` |

## Build errors

| 0.2 | 1.0 |
|---|---|
| `std::size_t n = q.try_pop_bulk(...)` | `mpmc::bulk_result`: `.count` and `.why` |
| `q.try_pop_bulk(...) == 0`, then `is_closed()` | `.why`. The old way [can lose elements](idea/04-api.md#batches) |
| `policy::compact` | `policy::interleaved` |
| `elastic_queue::segments()` | `segment_count()` |
| `q.reserve_segments(n);` result ignored | Warning: `[[nodiscard]]` |
| `#include <mpmc/handle.hpp>` | Gone. Handle types: `Queue::producer_handle`, `Queue::consumer_handle` |
| `mpmc::topology::detect`, `read`, `parse`, `cpu_set`, `cpu_facts`, `max_cpus` | Not public. `suggested_shards()` stays |
| `mpmc::trivial_element`, `mpmc::constructive_size`, the policy category tags | Not public |
| `mpmc::v1::...` spelled out | Never spell the inline namespace: `mpmc::...` |

## C

`mpmc.h` is source compatible. The shared library is `libmpmc.so.1` (was `libmpmc.so.0.2`): compile and link again. New since 0.2: lock-free, elastic and sharded kinds, per-thread ends, and `mpmc_push_n`, `mpmc_pop_n`, `mpmc_push_n_for`, `mpmc_pop_n_for`, which wait ([27-c-abi.md](idea/27-c-abi.md)).

## New, nothing to change

- `push_bulk`, `pop_bulk` and their `_for` and `_until` forms.
- A stop token as the optional last argument of every call that waits ([04-api.md](idea/04-api.md#waiting-and-stopping)).
