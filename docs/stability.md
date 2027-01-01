# 🔒 Stability from 1.0

**Source that uses documented names keeps compiling with every 1.x. C++ binaries do not mix across releases. C binaries do.** This page owns the promise; [migration.md](migration.md) covers 0.2 to 1.0.

## Source

Code that uses documented names from the public headers (`include/mpmc/*.hpp`, `mpmc.h`) compiles with every later 1.x. Documented: in [04-api.md](idea/04-api.md) or in a public header's comments.

Not covered, may change in any release:

| Not covered | Example |
|---|---|
| Anything in `detail` | `mpmc::detail::...`, `include/mpmc/detail/` |
| The inline namespace | `mpmc::v1_0_0` |
| `Cfg` | what `basic_queue<T, Cfg>` holds. Deducing it in your own template is fine |
| Undocumented `MPMC_` macros | documented ones: `MPMC_VERSION`, `MPMC_DESTRUCTIVE_SIZE`, `MPMC_VM_PORTABLE`, `MPMC_PARK_PORTABLE`, and those of `mpmc.h` |
| Forward declarations | include the header |
| Addresses of member functions | `&mpmc::queue<int>::try_push`: wrap it in a lambda |
| Explicit template arguments to member functions | `q.try_push_for<...>(...)` |
| `using namespace mpmc;` | a new name may collide with one of yours. `namespace policy = mpmc::policy;` is fine |
| Freedom from warnings | a later release may mark a result `[[nodiscard]]`. Do not turn warnings in these headers into errors: CMake's `find_package` and `FetchContent_Declare(... SYSTEM)` treat them as system headers |

Covered as well: the CMake targets `mpmc::mpmc`, `mpmc::c`, `mpmc::c_static` and `mpmc::c_shared`, and the pkg-config names `mpmc` and `mpmc-c`.

## Meaning

| Fixed for all of 1.x | May change in a minor release |
|---|---|
| Order | Layout and memory defaults |
| Close | Spin time |
| What each status means | Object size |
| `noexcept` | Shard advice (`suggested_shards()`) |
| No allocation on a bounded queue after construction | Speed |
| Default wait, role, progress and capacity policies | |

A new `status` value comes only from functions that are new too: a `switch` over the results of an old call stays complete.

## C++ binary: nothing across releases

- Each release has its own inline namespace. So does each build of one release that differs in this:

| Build | Name gets |
|---|---|
| Without exceptions | `_noexcept` |
| `MPMC_DESTRUCTIVE_SIZE=N` | `_spacing<N>` |
| `MPMC_VM_PORTABLE` (heap memory in place of mapped memory) | `_heap` |
| Portable parking ([07-waiting.md](idea/07-waiting.md#parking-primitives)) | `_condvar` |

- Both can live in one program. Passing a queue from one to the other does not link ([`detail/abi.hpp`](../include/mpmc/detail/abi.hpp)).
- **The linker cannot see** a queue inside your own struct, in a return type or in a global variable. Build everything that shares one with one release and one of the builds above, or put a C interface between.

## C binary

| Point | Rule |
|---|---|
| Name | soname `libmpmc.so.1` for all of 1.x. On Linux each function carries a symbol version (`MPMC_1.0`), so an older library is refused at program start |
| `mpmc.h` | Nothing declared changes. Functions, fields and values are only added |
| Counter | `MPMC_ABI_VERSION` counts the additions |
| Limits | `MPMC_ELEMENT_SIZE_MAX` and `MPMC_PARTS_MAX` may grow, which raises the counter |

The rules for additions: [27-c-abi.md](idea/27-c-abi.md).

## Compilers

A minor release may raise the oldest supported compiler. A patch release never does.

## Platforms

What CI runs, as of 2027-01 ([`ci.yml`](../.github/workflows/ci.yml)).

| Level | Platforms | Checked |
|---|---|---|
| **Supported** | Linux, x86-64 and arm64; GCC 14 and 15, Clang 20 and 22; libstdc++. Not every compiler runs on both | Unit, compile-fail, consumer and stress tests and the model checker on both. ASan, UBSan, TSan, ordering mutants and clang-tidy on x86-64; TSan on Arm weekly and on `main` |
| **Supported, fewer checks** | macOS arm64 14.4 or later, Apple Clang (CI runs macOS 26 only) | Build, tests, release rehearsal. No sanitizers, no model checker |
| | libc++, on Linux x86-64 (libc++ 22 only) | Unit tests |
| | Windows x64, Visual C++ 19.52 | Unit, stress and fuzz replay, release rehearsal: [what runs there](idea/17-testing-and-verification.md#windows) |
| **Should work, ungraded** | musl, BSD, macOS before 14.4, Intel Macs, Windows arm64, MinGW, RISC-V, POWER, 32-bit | Nothing: CI does not build them. A target without lock-free 64-bit atomics does not compile |

macOS, libc++ and Windows run on `main`, on tags, weekly, and on pull requests that touch platform code. On libc++ before 20, `std::stop_token` needs `-fexperimental-library`.

Security fixes: [SECURITY.md](../SECURITY.md).
