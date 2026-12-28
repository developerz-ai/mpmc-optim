# 🔗 C interface

**Not a second queue: the C library is the C++ queue instantiated for a few blob sizes, behind a table of functions.** The contract of every call is the comment in [`include/mpmc/mpmc.h`](../../include/mpmc/mpmc.h); this doc owns the decisions. Code: [`src/`](../../src), tests: [`tests/c_api/`](../../tests/c_api). C++ contract: [04-api.md](04-api.md).

## Contract decisions

| Decision | Why |
|---|---|
| Opaque `mpmc_queue*`; elements are `element_size` bytes, copied in and out, no alignment required | Callable from any language with a C FFI. Larger or owning payloads: queue a pointer or an index |
| `mpmc_options` starts with `struct_size`; later fields are appended and 0 means the old behaviour | Grows without breaking callers. Unknown flags, values or nonzero unknown bytes: `MPMC_INVALID`, never ignored |
| Fixed-width integers; no C enum in a struct or signature, no bitfields | Enum width is the compiler's choice |
| Status values are frozen, only appended: ok, full, empty, closed, timeout, invalid, no_memory | Bulk calls return a count, or a negated status when nothing moved |
| Failure is the return value: `errno` preserved, nothing printed or thrown | Built `-fno-exceptions -fno-rtti`; allocation failure is `MPMC_NO_MEMORY` |
| Timed calls report `MPMC_TIMEOUT`, never full or empty | One meaning per code |
| Wait modes: sleep (spin, then park) and spin | A spinning queue never looks for sleepers. There is no never-wait mode: use the `try_` calls |
| Memory: lazy (`calloc`), prefault, huge | One allocation per queue, holding the object and its slots ([08](08-arenas-and-allocators.md)) |

## Size classes

| Fact | Detail |
|---|---|
| Classes | blobs of 8, 16, 32, 64, 128, 256, 512, 1024 bytes; the next power of two at or above `element_size` |
| Instantiations | size x wait mode x (one-to-one or not) |
| Copy | Exactly `element_size` bytes, straight between caller and slot. A blocking call that has to wait goes through a blob on the stack |
| Roles | `spsc_ring` only when **both** single flags are set. One flag alone is accepted and changes nothing: it would double the library to save one uncontended CAS |

## Linking

| Rule | Detail |
|---|---|
| Targets | `mpmc::c` (static), `mpmc::c_shared` ([21](21-build-and-toolchain.md)) |
| No C++ runtime | On Linux the shared library links with `-nostdlib++`, so C, Rust, Go, Python or Bun hosts need no libstdc++ or libc++. The futex clock avoids `steady_clock::now()` for this ([07](07-waiting.md#which-clock)) |
| Symbols | Hidden visibility; only `mpmc_*` exported. [`symbols.cmake`](../../tests/c_api/symbols.cmake) reads the symbol table and fails otherwise |

## ABI promise

| Period | Promise |
|---|---|
| Before 1.0 | A minor release may break the ABI; the soname carries `major.minor` |
| From 1.0 | Nothing declared in `mpmc.h` changes: no value, field or signature. Additions raise `MPMC_ABI_VERSION`; soname 1 |

A host checks `mpmc_abi_version() >= MPMC_ABI_VERSION`. Struct sizes, offsets and constants are pinned by [`abi_test.c`](../../tests/c_api/abi_test.c).

## Undefined behaviour

Destroying a queue another thread is inside; breaking a `MPMC_SINGLE_*` promise; using a queue in a forked child except to destroy it; calling from a signal handler. A thread killed inside a call can leave the queue stuck ([06](06-progress-and-reclamation.md)).
