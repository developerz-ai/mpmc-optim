# 🔗 C interface

**Not a second queue: the C library is the C++ queues instantiated for a few blob sizes, behind a table of functions.** The contract of every call is the comment in [`include/mpmc/mpmc.h`](../../include/mpmc/mpmc.h); this doc owns the decisions. Code: [`src/`](../../src), tests: [`tests/c_api/`](../../tests/c_api). C++ contract: [04-api.md](04-api.md).

## Contract decisions

| Decision | Why |
|---|---|
| Opaque `mpmc_queue*`; elements are `element_size` bytes, copied in and out, no alignment required | Callable from any language with a C FFI. Larger or owning payloads: queue a pointer or an index |
| `mpmc_options` starts with `struct_size`; later fields are appended and 0 means the old behaviour | Grows without breaking callers. Unknown flags, values or nonzero unknown bytes: `MPMC_INVALID`, never ignored |
| Fixed-width integers; no C enum in a struct or signature, no bitfields | Enum width is the compiler's choice |
| Status values are frozen, only appended: ok, full, empty, closed, timeout, invalid, no_memory | Bulk calls return a count, or a negated status when nothing moved |
| `mpmc_options_problem` says which option is wrong, as a sentence. `MPMC_INVALID` stays the only status for it | A status per mistake would be ABI for ever, and a caller can only print it. The text is no ABI: it may change. It and `mpmc_create` decide with one function, `read_options()` in [`options.hpp`](../../src/options.hpp) |
| Failure is the return value: `errno` preserved, nothing printed or thrown | Built `-fno-exceptions -fno-rtti`; allocation failure is `MPMC_NO_MEMORY` |
| Timed calls report `MPMC_TIMEOUT`, never full or empty | One meaning per code |
| `mpmc_push_n` and `mpmc_pop_n` wait. They compose the calls that are there: runs, and one element per wait. Partly done is the count, and the next call says why | No instantiation of their own: 1.2 KB for all kinds together (GCC 16, x86-64). C++ has the same semantics in `push_bulk` and `pop_bulk` |
| `mpmc_push_n_for` has one timeout for the whole batch, from the end of its first run of elements on. It ends the call with room left or not | A timeout per wait would let a slow consumer stretch the call to `count` timeouts, and a long batch takes time of its own |
| Wait modes: sleep (spin, then park) and spin | A spinning queue never looks for sleepers. There is no never-wait mode: use the `try_` calls |
| Memory: lazy, prefault, huge | One allocation per queue, holding the object and everything it uses ([08](08-arenas-and-allocators.md)). Nothing is allocated after `mpmc_create` and `mpmc_open_*` |
| Lazy: `calloc` below 1 MiB, a mapping of its own from there on (`detail::lazy_threshold`) | glibc serves a large block from the heap once such a block was freed ([`M_MMAP_THRESHOLD`](https://man7.org/linux/man-pages/man3/mallopt.3.html) grows up to 32 MiB), and `calloc` then writes all of it |
| `mpmc_create` needs about 10 KB of stack, 13 KB when it picks the shards | Hosts run threads with 64 KiB. Measured on Linux x86-64, thread descriptor included, as of 2026-12; the test allows 24 KiB |

## Kinds

`mpmc_options.kind` selects the C++ queue, `parts` its segments or shards. `capacity` counts one part; `mpmc_capacity` is all parts.

| `MPMC_KIND_` | C++ | `parts` | `MPMC_SINGLE_*` |
|---|---|---|---|
| `BOUNDED` (0) | `mpmc::queue` | must be 0 | both: `spsc_ring` |
| `LOCK_FREE` | `mpmc::queue` with `policy::lock_free` | must be 0 | both: `spsc_ring`, which is wait-free |
| `ELASTIC` | `mpmc::elastic_queue` | most segments, 1 to 4096; 0 is invalid | accepted, change nothing |
| `SHARDED` | `mpmc::sharded_queue` | shards, 1 to 4096; 0 is `topology::suggested_shards()`: at most 64, and at most what affinity and the CPU quota allow | invalid: a promise about one thread, for a queue that is there for many |

- **Elastic: `mpmc_create` reserves every segment.** Without exceptions, an allocator that refuses ends the process inside the push ([`raise.hpp`](../../include/mpmc/detail/raise.hpp)), and a C library must not do that. So the refusal moves to `mpmc_create`, before there is a queue, and no push allocates.
  - Gained: no failure for memory after `mpmc_create`, no system call in a push that grows.
  - Price: address space for the whole limit (Windows: commit charge), about 1 KiB of written memory per segment, and pages of a burst stay until `mpmc_destroy`.
  - Kept: with `MPMC_MEMORY_LAZY` a segment's slots are not touched before its first use. Measured as of 2026-12 with `mincore`, Linux x86-64, 4 KiB pages, 64 segments of 1 MiB: 11 of 16,512 pages exist after `mpmc_create`, 768 while a backlog of one to two segments moves through, all after a burst. [`memory_test.c`](../../tests/c_api/memory_test.c) checks it. A queue below 1 MiB comes from the heap and is zeroed at once.
- **Sharded: at least `mpmc_parts` consumer ends, all popping.** A consumer end leaves its own shard only when that is empty. With fewer ends than shards, the elements of a shard that is no end's own can wait for ever, and so can a push that found it full. Ends take the shards in turn, so that many opened in a row cover all. An end opened in place of a destroyed one takes the next in turn and can leave the old shard without one: a worker hands its end to its successor.
- **No default for elastic `parts`.** It bounds the memory, and only the caller knows the bound.
- `mpmc_parts` returns the number in use. After `parts = 0` a caller has to read it, to know how many consumer ends to open.

## Ends

`mpmc_open_producer` and `mpmc_open_consumer` give one thread's access in one direction: the C++ handle. An end is an `mpmc_queue*`, so there is no second family of push and pop functions.

```c
mpmc_queue* end;
if (mpmc_open_producer(queue, &end) != MPMC_OK) return 1;
mpmc_push(end, &item);
mpmc_destroy(end);   /* the end; mpmc_close(end) would close the queue */
```

| Decision | Why |
|---|---|
| Sharded: required. A push or pop on the queue itself is `MPMC_INVALID` | It has no shard and no order to give |
| Other kinds: optional, one indirect call dearer | One code path in the caller for every kind |
| The wrong direction is `MPMC_INVALID` | The function table of an end has the other half filled with refusals: no check on the path that works |
| The queue and its ends are counted; the last one destroyed frees the memory | Garbage collectors run finalisers in any order. The alternative, undefined behaviour, costs a host language a registry of ends |
| `mpmc_close`, `mpmc_capacity`, `mpmc_size_approx` on an end: the whole queue | One meaning per function |

The count has the only two orderings of the C library, `holder_orders` in [`object.hpp`](../../src/object.hpp):

| Operation | Order | Pairs with |
|---|---|---|
| open: `fetch_add` | relaxed | Nothing. The caller holds an object that is counted already, and nothing is published |
| destroy: `fetch_sub` | acq_rel | Itself: what each holder did happens before the last one frees the block. Weakened to relaxed, `c_api_threads_test` fails under TSan |

## Size classes

| Fact | Detail |
|---|---|
| Bounded | blobs of 8, 16, 32, 64, 128, 256, 512, 1024 bytes; the smallest that holds `element_size` |
| Other kinds | 8, 32, 128, 1024. A 16-byte element costs 40 bytes instead of 24 |
| Instantiations | kind x size x wait mode, and one-to-one x size x wait mode |
| Library size | Stripped `libmpmc.so`, `-O3`, x86-64, as of 2027-01: 695 KB (GCC 16; Clang 22: 666; the one in the 1.1.0 release, GCC 14: 658). Of 572 KB in 2026-12 the bounded kind alone was 240; eight sizes for every kind would have been 920 |
| Copy | Exactly `element_size` bytes, straight between caller and slot. A pop that has to wait goes through a blob on the stack |
| Roles | `spsc_ring` only when **both** single flags are set. One flag alone is accepted and changes nothing: it would double the library to save one uncontended CAS |

## Linking

| Rule | Detail |
|---|---|
| Targets | `mpmc::c_static`, `mpmc::c_shared`, and `mpmc::c` for whichever is there, the static one if both are. `mpmc-c` for pkg-config ([21](21-build-and-toolchain.md#consumer-packaging)) |
| In somebody else's CMake project | `MPMC_BUILD_C_API` builds the static and the shared library. `FetchContent_Declare(mpmc EXCLUDE_FROM_ALL ...)`, CMake 3.28, builds only the one that a target links: one long compile instead of two. Not the default: a project that loads the shared library at run time, or installs it, would miss it |
| ThreadSanitizer, MemorySanitizer | Need the library compiled with the same option. Through a prebuilt one they miss its atomics and its writes: a false race on what a popped pointer points to, a false uninitialised value (Clang 22, Linux x86-64, as of 2027-01). AddressSanitizer does not mind |
| No C++ runtime | On Linux the shared library links with `-nostdlib++`, so C, Rust, Go, Python or Bun hosts need no libstdc++ or libc++. The futex clock avoids `steady_clock::now()` for this ([07](07-waiting.md#which-clock)). On Windows the DLL contains the Visual C++ runtime (`/MT`); the static library uses `/MD`, as the program it goes into does by default |
| Two versions in one process | An exported function never calls another exported one: the dynamic linker may bind that call to the version that was loaded first, whose objects are laid out differently. They share internal functions. `symbols.cmake` refuses a relocation against an own export, and [`two_versions_test.c`](../../tests/c_api/two_versions_test.c) loads the library beside a decoy |
| glibc 2.17 or newer | For the prebuilt Linux libraries; `clock_gettime` is the newest symbol (`objdump -T`, x86-64, as of 2027-01). Run on CentOS 7. A call such as `strtoull` raises it unseen: in C++23 that is `__isoc23_strtoull` of glibc 2.38. [`prebuilt.ts`](../../scripts/lib/release/prebuilt.ts) refuses to pack such a library |
| Configurations have names | `mpmc_c::sleeping` and five more ([`kinds.hpp`](../../src/kinds.hpp)) derive from the policies they stand for. The type's name is in every symbol, and the list of policies made names most of the static library |
| Symbols | Hidden visibility; only the functions of `mpmc.h` are exported, each by name under a version in [`exports.map`](../../src/exports.map). [`symbols.cmake`](../../tests/c_api/symbols.cmake) fails when header, map and symbol table differ |

## ABI promise

In all of 1.x nothing declared in `mpmc.h` changes: no value, field or signature. A library before 1.0 promised nothing beyond its minor version.

| What says it | Who reads it |
|---|---|
| Soname `libmpmc.so.1`, in all of 1.x | The dynamic linker. A build between 0.2.0 and the tag `v1.0.0` has it too: its ABI is that of 1.0 |
| Symbol versions: `MPMC_1.0`, and `MPMC_1.2` with what 1.2 added. 1.1 added nothing | The dynamic linker, when a program starts: an older library is refused there, and not at the first call of a missing function |
| `MPMC_ABI_VERSION`, raised by every addition and by a higher `_MAX` limit | A host that loads the library by hand, and an older struct |

Adding a function: declare it, a new node at the end of `exports.map`, a line in [`abi_test.c`](../../tests/c_api/abi_test.c) and one in `decoy.c`. The lists in [`two_versions_test.c`](../../tests/c_api/two_versions_test.c) say what each release has: a new one gets its own, and a released one is never edited.

| `MPMC_ABI_VERSION` | Added |
|---|---|
| 1 | The bounded queue. `mpmc_options` has 32 bytes |
| 2, in 1.0.0 | `kind` and `parts` (40 bytes), `mpmc_open_producer`, `mpmc_open_consumer`, `mpmc_parts`, `mpmc_push_n`, `mpmc_pop_n`, `mpmc_push_n_for`, `mpmc_pop_n_for` |
| 3, in 1.2.0 | `mpmc_options_problem` |

A host checks `mpmc_abi_version() >= MPMC_ABI_VERSION`. Struct sizes, offsets and constants are pinned by [`abi_test.c`](../../tests/c_api/abi_test.c).

## Undefined behaviour

Destroying a queue or an end another thread is inside; two threads at once pushing or popping through one end; breaking a `MPMC_SINGLE_*` promise; using a queue in a forked child except to destroy it; calling from a signal handler. A thread killed inside a call can leave the queue stuck ([06](06-progress-and-reclamation.md)).
