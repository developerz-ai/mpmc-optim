# ⚡ mpmc-optim

> **Multi-producer multi-consumer queues for C++23: bounded, lock-free, sharded and elastic. Header-only, no dependencies, with a C library for other languages.**

[![ci](https://github.com/developerz-ai/mpmc-optim/actions/workflows/ci.yml/badge.svg)](https://github.com/developerz-ai/mpmc-optim/actions/workflows/ci.yml) [![release](https://img.shields.io/github/v/release/developerz-ai/mpmc-optim)](https://github.com/developerz-ai/mpmc-optim/releases) [![MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)

## 🧭 Pick a queue

| You need | Use | Order | The price |
|---|---|---|---|
| A bounded queue. Start here | `mpmc::queue<T>` | FIFO | A thread suspended mid-operation can hold up the others |
| A suspended thread must not stop the rest | `mpmc::queue<T, mpmc::policy::lock_free>` | FIFO | 6 + 4 shared atomic read-modify-writes per push + pop, against 1 + 1, shared by up to 16 elements in a batch: far slower than `queue` where [measured](docs/benchmarks.md#every-queue) |
| Room for bursts without reserving it up front | `mpmc::elastic_queue<T>` | FIFO | Growing allocates; no segment is freed before the queue is destroyed; slower than `queue` one element at a time where [measured](docs/benchmarks.md#every-queue) |
| Less contention on one head and tail | `mpmc::sharded_queue<T>` | Per producer handle only | `full` is per shard; with one shard it is pointless |

`#include <mpmc/mpmc.hpp>` brings all of them. They share their operation names, but not every meaning: [which queue, in detail](docs/idea/04-api.md#which-queue).

## 🚀 Quick start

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

## 📦 Batches and stopping

`pop_bulk` waits for one element, then takes what else is there. It returns a count and why: `ok`, `closed` or, after a stop, `empty`. Every call that waits takes a `std::stop_token` as an optional last argument.

```cpp batch
// check: run
#include <array>
#include <cstdio>
#include <stop_token>
#include <thread>
#include <mpmc/mpmc.hpp>

int main() {
  mpmc::queue<int> q(1024);
  std::jthread worker([&q](std::stop_token stop) {
    std::array<int, 64> batch{};
    while (const auto got = q.pop_bulk(batch.begin(), batch.size(), stop)) {
      for (std::size_t i = 0; i < got.count; ++i) std::printf("%d\n", batch[i]);
    }
  });
  const std::array<int, 3> jobs{1, 2, 3};
  if (!q.push_bulk(jobs)) return 1;  // waits until all are in
  q.close();  // the worker drains, then leaves
  worker.join();
}
```

To stop without draining, do both: `worker.request_stop()` and `q.close()`. The worker leaves at its next pop, and `close()` releases the producers that wait in `push()`: a stop request alone leaves them asleep. What is left is yours, `while (auto job = q.pop())` [until `closed`](docs/idea/04-api.md#waiting-and-stopping).

A loop that takes batches ends on `why`, never on `is_closed()` after an empty answer, [which loses elements](docs/idea/04-api.md#batches).

## 🧩 The other queues

**Lock-free.** For threads that the scheduler or a higher priority can stop at any point. A stopped push or pop costs one slot, a stopped batch no more than its elements; the others go on. [Example](examples/lock_free.cpp).

```cpp lock-free
// check: run
#include <mpmc/mpmc.hpp>

int main() {
  mpmc::queue<int, mpmc::policy::lock_free> q(1024);
  if (q.push(42) != mpmc::status::ok) return 1;
  return q.pop() == 42 ? 0 : 2;
}
```

**Elastic.** One bounded ring while consumers keep up; more are linked when they do not. The segment limit has no default: you say what a stalled consumer may cost. [Example](examples/elastic.cpp).

```cpp elastic
// check: run
#include <mpmc/mpmc.hpp>

int main() {
  mpmc::elastic_queue<int> q(256, 16);  // 256 slots a segment, at most 16 segments
  for (int i = 0; i < 1000; ++i) {
    if (q.try_push(i) != mpmc::status::ok) return 1;  // grows instead of saying full
  }
  return q.pop() == 0 ? 0 : 2;
}
```

**Sharded.** Several rings; each producer handle stays on one. What one handle pushed stays in order; between handles there is none. [Example](examples/sharded.cpp).

```cpp sharded
// check: run
#include <atomic>
#include <thread>
#include <vector>
#include <mpmc/mpmc.hpp>

int main() {
  constexpr std::size_t consumers = 3;
  // 1024 slots a shard. Not more shards than consumers: see below.
  mpmc::sharded_queue<int> q(1024, mpmc::topology::suggested_shards(consumers));
  std::atomic<int> sum = 0;
  {
    std::vector<std::jthread> threads;
    for (std::size_t i = 0; i < consumers; ++i) {
      threads.emplace_back([&] {
        auto in = q.consumer();  // one handle per thread, at home in the next shard
        while (const auto v = in.pop()) sum += *v;
      });
    }
    auto out = q.producer();
    for (int i = 1; i <= 10; ++i) {
      if (out.push(i) != mpmc::status::ok) return 1;
    }
    q.close();
  }
  return sum == 55 ? 0 : 2;
}
```

A consumer looks beyond its home shard only when that is empty. So have at least as many consumers as shards, all popping: an element in a shard that is nobody's home [can wait for ever](docs/idea/04-api.md#sharded_queue).

## ✅ What you get

- **Bounded.** A capacity or a limit is fixed at construction. No push or pop allocates, except a push that grows an elastic queue.
- **FIFO.** One order for the whole queue, not only per producer. The sharded queue is the exception.
- **You choose per call.** `push` and `pop` wait, `try_push` and `try_pop` never do, `try_push_for` and `try_pop_for` give up after a timeout, a stop token ends any wait. `full` and `empty` mean "not right now". Bulk forms move many elements at once, waiting or not.
- **Close and drain.** After `close()` pushes are refused, pops hand out what is left and then report `closed`. Every waiting thread wakes up.
- **Failure is a value.** Every operation is `noexcept`. So an element needs a move constructor and a destructor that do not throw. To push a copy, copying must not throw either: a `std::string` goes in with `push(std::move(s))`.
- **Mutex-free by default, not lock-free.** A thread that the system suspends in the middle of a push or pop can hold up the others until it runs again. Lock-free only with `policy::lock_free`, and [only for what it says](docs/idea/06-progress-and-reclamation.md#what-policylock_free-claims).

## 📦 Install

Needs C++23. CI builds with GCC 14 and 15, Clang 20 and 22 and Apple Clang, on x86-64 and Arm, and with Visual C++ 19.52 (Visual Studio 2026) on x86-64. Linux is the platform with every check; macOS, libc++ and Windows get fewer ([support table](docs/stability.md#platforms)). On Windows the tests run but the model checker and the simulator do not: [what runs there](docs/idea/17-testing-and-verification.md#windows).

From 1.0, source that uses documented names compiles with every later 1.x, and C++ binaries do not mix across releases: [stability](docs/stability.md). Coming from 0.2: [migration](docs/migration.md), some changes are silent.

**One header**

```bash
curl -fL --create-dirs -o include/mpmc/mpmc.hpp \
  https://github.com/developerz-ai/mpmc-optim/releases/latest/download/mpmc.hpp
c++ -std=c++23 -pthread -Iinclude main.cpp
```

With Visual C++ the last line is `cl /std:c++latest /EHsc /Iinclude main.cpp`.

**CMake.** Each [release](https://github.com/developerz-ai/mpmc-optim/releases) repeats these lines with its own version.

```cmake
include(FetchContent)
FetchContent_Declare(mpmc
  URL https://github.com/developerz-ai/mpmc-optim/releases/download/v1.1.0/mpmc-1.1.0.tar.gz)
FetchContent_MakeAvailable(mpmc)
target_link_libraries(app PRIVATE mpmc::mpmc)
```

With [CPM](https://github.com/cpm-cmake/CPM.cmake) the first four lines are `CPMAddPackage("gh:developerz-ai/mpmc-optim@1.1.0")`. If your own project installs and exports a target that links mpmc, `set(MPMC_INSTALL ON)` first.

**From source**, for the C++ headers, or with the C library beside them

```bash
cmake -B build -D MPMC_BUILD_C_API=OFF && sudo cmake --install build
cmake -B build -D MPMC_BUILD_C_API=ON && cmake --build build -t mpmc_c mpmc_c_shared && sudo cmake --install build
```

Then `find_package(mpmc CONFIG REQUIRED)` works, and for pkg-config and Meson `mpmc`, or `mpmc-c` for a C program.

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
| More threads than cores, or threads that idle most of the time: sleep at once. Costs speed under load | `park` |
| Waiting threads that never sleep, each keeping a core busy | `spin` |
| Only the `try_` calls, and no cost for waking anybody | `no_wait` |
| Exactly one producing or one consuming thread | `single_producer`, `single_consumer` |
| The slots inside the queue object | `static_capacity<1024>` |
| Neighbouring slots that never share a cache line | `padded` |
| Elements of up to 24 bytes, consecutive ones on different cache lines. Measure it against the default | `interleaved` |
| Even a small queue to take memory only as it fills. From 1 MiB on, every queue does | `lazy_memory` |
| Page faults paid at construction, not by push and pop | `prefaulted_memory`, `huge_pages` |
| Misuse caught at run time: roles, handles, re-entry, a queue destroyed in use | `checked` |
| A stopped thread that costs one slot, not the queue | `lock_free` |

A second thread on a `single_` side is undefined behaviour, and `checked` is how to find it. More programs: [examples](examples).

## 🔌 C and other languages

Every queue behind one C11 header, for elements of up to 1024 bytes. `options.kind` picks bounded (the default), lock-free, elastic or sharded. `options.parts` is the number of segments, which an elastic queue must be given, or of shards. A sharded queue is used through one end per thread, `mpmc_open_producer` and `mpmc_open_consumer`: [kinds](docs/idea/27-c-abi.md#kinds).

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

If `mpmc_create` says `MPMC_INVALID`, `mpmc_options_problem(&options)` says which field is wrong, from 1.2 on.

Take a prebuilt `mpmc-c-<platform>.tar.gz` from the release (Linux x64 and arm64, macOS arm64, Windows x64), or compile the one source file in `mpmc-c-amalgamated.tar.gz`, which ThreadSanitizer and MemorySanitizer need. Each has a `README.txt` with the compiler commands. In CMake, link `mpmc::c` or `mpmc::c_shared`. With FetchContent, `set(MPMC_BUILD_C_API ON)` first. That compiles both, and with `FetchContent_Declare(mpmc EXCLUDE_FROM_ALL ...)` (CMake 3.28) only the one you link.

Batches that wait are `mpmc_push_n` and `mpmc_pop_n`, with `_for` forms. The shared library is `libmpmc.so.1` for all of 1.x and needs no C++ runtime installed, so anything that can call C can load it. There are [short programs](examples/ffi) in C, Python, TypeScript (Bun), Rust and Go, and an untested one in Zig. The contract is in [`mpmc.h`](include/mpmc/mpmc.h).

## 🛡️ Why believe it

- A [model checker](tests/model) runs small programs through every execution of the C++20 memory model (load buffering aside), so also through the reorderings that x86 hides. Then memory orderings are weakened one at a time, and a program has to fail. Where none does, or none can be run, [the memory model doc](docs/idea/05-memory-model.md) says so.
- A [simulator](tests/sim) runs random programs, blocking calls included, under random schedules that a seed repeats, and asks every sleeping thread whether it should be awake.
- [Stress tests](tests/stress) look for lost, duplicated and reordered elements, also under ThreadSanitizer, AddressSanitizer and UBSan, and on Arm machines.
- These find bugs. They do not prove that there are none.

## 🏎️ Benchmarks

[Results](docs/benchmarks.md) against other queues on x86-64 and Arm, with machine, compiler and spread, and the cells we lose first. All of them come from machines with 4 CPUs: nothing is known yet about many cores. Anybody can repeat them: [`bench.yml`](.github/workflows/bench.yml) on GitHub's runners, or `bun scripts/bench.ts` on a quiet machine. [How we measure](docs/idea/19-benchmarking.md).

## 📚 Read on

| Topic | Doc |
|---|---|
| Every call, its results and the element rules | [API](docs/idea/04-api.md) |
| What 1.x promises, where it runs | [Stability](docs/stability.md) |
| From 0.2 | [Migration](docs/migration.md) |
| The algorithms and their proofs | [Algorithms](docs/idea/03-algorithms.md) |
| Which ordering pairs with which | [Memory model](docs/idea/05-memory-model.md) |
| Everything else, one topic per file | [Map](docs/idea/README.md) |

[Contributing](CONTRIBUTING.md) · [Security](SECURITY.md) · [Packaging files](packaging) · [MIT licence](LICENSE)
