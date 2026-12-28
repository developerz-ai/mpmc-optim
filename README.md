# ⚡ mpmc-optim

> **A bounded multi-producer multi-consumer queue for C++23. Header-only, no dependencies, with a C library for other languages.**

[![ci](https://github.com/developerz-ai/mpmc-optim/actions/workflows/ci.yml/badge.svg)](https://github.com/developerz-ai/mpmc-optim/actions/workflows/ci.yml) [![release](https://img.shields.io/github/v/release/developerz-ai/mpmc-optim)](https://github.com/developerz-ai/mpmc-optim/releases) [![MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

```cpp
// check: run
#include <cstdio>
#include <thread>
#include <mpmc/mpmc.hpp>

int main() {
  mpmc::queue<int> jobs(1024);
  std::thread worker([&] {
    while (auto job = jobs.pop()) std::printf("job %d\n", *job);  // until closed and drained
  });
  for (int i = 0; i < 3; ++i) {
    if (jobs.push(i) != mpmc::status::ok) break;  // waits while full, fails once closed
  }
  jobs.close();
  worker.join();
}
```

## ✅ What you get

- **Bounded.** The capacity is fixed at construction and rounded up to a power of two. No push or pop allocates.
- **FIFO.** One order for the whole queue, not only per producer.
- **You choose per call.** `push` and `pop` wait, `try_push` and `try_pop` never do, `try_push_for` and `try_pop_for` give up after a timeout. `full` and `empty` mean "not right now". Bulk forms move many elements at once.
- **Close and drain.** After `close()` pushes are refused, pops hand out what is left and then report `closed`. Every waiting thread wakes up.
- **Failure is a value.** Every operation is `noexcept`. So an element needs a move constructor and a destructor that do not throw.
- **Mutex-free, not lock-free.** A thread that the system suspends in the middle of a push or pop can hold up the others until it runs again.

## 📦 Install

Needs C++23. CI builds with GCC 14 and 15, Clang 20 and 22 and Apple Clang, on x86-64 and Arm. Windows is not supported yet. While the version is 0.x, a minor release may change the API.

**One header**

```bash
curl -fL --create-dirs -o include/mpmc/mpmc.hpp \
  https://github.com/developerz-ai/mpmc-optim/releases/latest/download/mpmc.hpp
c++ -std=c++23 -pthread -Iinclude main.cpp
```

**CMake.** Each [release](https://github.com/developerz-ai/mpmc-optim/releases) repeats these lines with its own version.

```cmake
include(FetchContent)
FetchContent_Declare(mpmc
  URL https://github.com/developerz-ai/mpmc-optim/releases/download/v0.1.0/mpmc-0.1.0.tar.gz)
FetchContent_MakeAvailable(mpmc)
target_link_libraries(app PRIVATE mpmc::mpmc)
```

With [CPM](https://github.com/cpm-cmake/CPM.cmake) the first four lines are `CPMAddPackage("gh:developerz-ai/mpmc-optim@0.1.0")`. After an install, `find_package(mpmc CONFIG REQUIRED)` works, and `mpmc` for pkg-config and Meson.

**vcpkg**, then `find_package(mpmc CONFIG REQUIRED)`

```bash
curl -fL https://github.com/developerz-ai/mpmc-optim/releases/latest/download/mpmc-vcpkg.tar.gz | tar -xz
vcpkg install mpmc --overlay-ports=mpmc-vcpkg
```

**Conan 2**, then require `mpmc/<version>`

```bash
curl -fL https://github.com/developerz-ai/mpmc-optim/releases/latest/download/mpmc-conan.tar.gz | tar -xz
conan create mpmc-conan --build=missing --settings=compiler.cppstd=23
```

## 🎛️ Policies

Compile-time choices, in any order: `mpmc::queue<job, mpmc::policy::park, mpmc::policy::single_consumer>`. Start with none.

| You need | Policy |
|---|---|
| Waiting threads that spin briefly, then sleep | none, the default |
| More threads than cores: sleep at once | `park` |
| Waiting threads that never sleep, each keeping a core busy | `spin` |
| Only the `try_` calls, and no cost for waking anybody | `no_wait` |
| Exactly one producing or one consuming thread | `single_producer`, `single_consumer` |
| The slots inside the queue object | `static_capacity<1024>` |
| Neighbouring slots that never share a cache line | `padded` |
| Mostly large batches | `contiguous` |
| Even a small queue to take memory only as it fills. From 1 MiB on, every queue does | `lazy_memory` |
| Page faults paid at construction, not by push and pop | `prefaulted_memory`, `huge_pages` |
| Misuse caught at run time: roles, handles, re-entry | `checked` |

A second thread on a `single_` side is undefined behaviour, and `checked` is how to find it. More programs: [examples](examples).

## 🔌 C and other languages

The same queue behind a C11 header, for elements of up to 1024 bytes:

```c
#include <mpmc/mpmc.h>
#include <stdio.h>

int main(void) {
  mpmc_options options = MPMC_OPTIONS_INIT;
  options.capacity = 1024;
  options.element_size = sizeof(int);
  mpmc_queue* jobs;
  if (mpmc_create(&options, &jobs) != MPMC_OK) return 1;

  int job = 42;
  mpmc_push(jobs, &job);
  mpmc_close(jobs);
  while (mpmc_pop(jobs, &job) == MPMC_OK) printf("job %d\n", job);
  mpmc_destroy(jobs);
}
```

Take a prebuilt `mpmc-c-<platform>.tar.gz` from the release, or compile the one source file in `mpmc-c-amalgamated.tar.gz`. In CMake, link `mpmc::c` or `mpmc::c_shared`. FetchContent builds them after `set(MPMC_BUILD_C_API ON)`.

The library needs no C++ runtime, so anything that can call C can load it. There are [short programs](examples/ffi) in C, Python, TypeScript (Bun) and Rust, and untested ones in Go and Zig. The contract is in [`mpmc.h`](include/mpmc/mpmc.h).

## 🛡️ Why believe it

- A [model checker](tests/model) runs small programs through every execution of the C++20 memory model (load buffering aside), so also through the reorderings that x86 hides. Then each memory ordering is weakened in turn, and a program has to fail.
- [Stress tests](tests/stress) look for lost, duplicated and reordered elements, also under ThreadSanitizer, AddressSanitizer and UBSan, and on Arm machines.
- These find bugs. They do not prove that there are none.

## 🏎️ Benchmarks

No numbers yet. Once measured, results go to `bench/results`, each with its machine, compiler and spread. To measure on yours: [`bench`](bench), and [how we measure](docs/idea/19-benchmarking.md).

## 📚 Read on

| Topic | Doc |
|---|---|
| Every call, its results and the element rules | [API](docs/idea/04-api.md) |
| The algorithm and its proof | [Algorithms](docs/idea/03-algorithms.md) |
| Which ordering pairs with which | [Memory model](docs/idea/05-memory-model.md) |
| Everything else, one topic per file | [Map](docs/idea/README.md) |

[Contributing](CONTRIBUTING.md) · [Security](SECURITY.md) · [Packaging files](packaging) · [MIT licence](LICENSE)
