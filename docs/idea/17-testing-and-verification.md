# ✅ Testing and verification

**A correctness claim needs a checker that fails when the code is wrong. Prove that with ordering mutation: weaken each `memory_order`, and some test or checker must fail.** Stress on x86 alone cannot kill those mutants.

As of 2026-12. The suite is in [`tests/`](../../tests), one CTest label per layer. External tools (GenMC, rr) have not been run here: their rows cite docs.

## Layers

| Layer | Finds | Misses |
|---|---|---|
| `static_assert` / constexpr | Ticket math, wrap, layout | Anything concurrent |
| Compile-fail | A constraint that stopped rejecting: a waiting bulk call with `no_wait`, a bulk copy of a move-only type, an ignored `bulk_result` among them | |
| Unit, single thread | Full, empty, wrap, move-only, destructor counts (I6) | Races |
| Differential fuzz (libFuzzer) against a model | Sequential logic | Races |
| Stress with oracle, linearizability | I1, I2, I3, linearizability on real schedules | Rare schedules, weak memory on x86 |
| Simulated schedules | Wrong interleavings, lost wakes, wrong `full`, `empty`, `closed`: up to six threads, blocking and timed calls | Weak memory; a schedule that random choice rarely draws |
| TSan stress | Data races on executed schedules | Fences, weak-memory-only bugs ([16](16-sanitizers-and-valgrind.md#tsan)) |
| Model checker, mutation | All executions of a small program under a weak model | Large programs, load buffering |
| Arm hardware | Real weak-memory behaviour | Low probability per run |

| Label | Directory |
|---|---|
| `unit` | `tests/unit`, `tests/memory`, part of `tests/c_api` |
| `compile-fail` | `tests/compile-fail` |
| `stress` | `tests/stress`, `tests/sim`, pool and C threads tests |
| `model`, `mutation` | `tests/model` |
| `fuzz` | `tests/fuzz` |
| `consumer` | `tests/consumer`: every install route |
| `c_api` | `tests/c_api` ([27-c-abi.md](27-c-abi.md)) |

## Compile-time tests

Use for everything that does not need a thread. Compile-fail cases go through a concept, so no build-system harness is needed.

```cpp
// check: compile
#include <concepts>
#include <cstdint>
#include <limits>
#include <memory>
#include <type_traits>
#include <utility>

// Ticket arithmetic under test. In the library these live in one header and are
// the only place that compares tickets.
constexpr std::uint64_t slot_index(std::uint64_t ticket, std::uint64_t capacity) noexcept {
  return ticket & (capacity - 1);
}
constexpr std::int64_t ticket_distance(std::uint64_t a, std::uint64_t b) noexcept {
  return static_cast<std::int64_t>(a - b);  // modular, then reinterpret: wrap-safe within 2^63
}

constexpr std::uint64_t max = std::numeric_limits<std::uint64_t>::max();
static_assert(slot_index(max, 8) == 7);
static_assert(slot_index(max + 1, 8) == 0);            // wraps to ticket 0
static_assert(ticket_distance(max + 3, max) == 3);     // ordering survives the wrap
static_assert(ticket_distance(max, max + 3) == -3);
static_assert(!(max + 3 > max));                       // the naive compare is wrong here

// Compile-fail tests without a build-system harness: assert that the misuse is ill-formed.
template <class T>
concept QueueElement = std::is_nothrow_move_constructible_v<T> && std::is_nothrow_destructible_v<T>;

template <QueueElement T>
struct Queue {
  Queue() = default;
  Queue(const Queue&) = delete;
  Queue& operator=(const Queue&) = delete;
  bool try_push(T&&) noexcept { return false; }
};

struct ThrowingMove {
  ThrowingMove(ThrowingMove&&) noexcept(false) {}
};
template <class T>
concept Instantiable = requires { typename Queue<T>; };

static_assert(Instantiable<std::unique_ptr<int>>);
static_assert(!Instantiable<ThrowingMove>);
static_assert(!std::copyable<Queue<int>>);

// A requires-expression outside a template is a hard error, not `false`: go through a concept.
template <class Q, class Arg>
concept CanPush = requires(Q q, Arg&& a) { q.try_push(std::forward<Arg>(a)); };
static_assert(CanPush<Queue<int>, int>);
static_assert(!CanPush<Queue<int>, const int&>);  // no silent copy of an lvalue
```

Also keep the three dangling/lock negative cases from [15](15-static-analysis.md#thread-safety-and-lifetime-annotations) as expected-diagnostic builds.

## Stress design

| Rule | Why |
|---|---|
| Item = (producer id, per-producer sequence) | Makes loss, duplication and reorder each detectable |
| Conservation: popped count == pushed count, queue empty at end | I1 |
| Checksum of all items in and out | Catches a torn or duplicated element that count alone hides |
| Each consumer checks that sequences from one producer only increase | I2. Sound: one consumer's pops are ordered in real time |
| Tiny capacity (2 to 8) and more threads than cores | Full, empty and lap paths run constantly; preemption inside the window |
| Start sequences and tickets 3 below 2^64 | Wrap is exercised in the first lap, not after centuries. Needs a test-only constructor taking the initial ticket |
| Non-trivial payload (`unique_ptr`, counted type) | ASan then sees double pop as double free, loss as leak |
| Fixed iteration count, seed printed | Reproducible; never time-bounded pass criteria |

```cpp
// check: run
// Stress oracle: conservation (I1), per-producer FIFO (I2), checksum. The queue is a
// mutex-backed stand-in; swap in the real one. Tickets start 3 below wrap.
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

struct Item {
  std::uint32_t producer;
  std::uint64_t seq;  // per-producer, strictly increasing
};

class StandInQueue {
 public:
  explicit StandInQueue(std::size_t capacity) : capacity_{capacity} {}
  [[nodiscard]] bool try_push(Item v) {
    const std::scoped_lock lock{m_};
    if (q_.size() == capacity_) { return false; }
    q_.push_back(v);
    return true;
  }
  [[nodiscard]] std::optional<Item> try_pop() {
    const std::scoped_lock lock{m_};
    if (q_.empty()) { return std::nullopt; }
    const Item v = q_.front();
    q_.pop_front();
    return v;
  }

 private:
  std::mutex m_;
  std::deque<Item> q_;
  std::size_t capacity_;
};

int main() {
  constexpr std::uint32_t producers = 3;
  constexpr std::uint32_t consumers = 3;
  constexpr std::uint64_t per_producer = 20'000;
  constexpr std::uint64_t first_seq = UINT64_MAX - 2;  // wraps after 3 items

  StandInQueue q{8};  // tiny capacity: full and empty paths run constantly
  std::atomic<std::uint64_t> popped{0};
  std::atomic<std::uint64_t> sum_in{0};
  std::atomic<std::uint64_t> sum_out{0};
  std::atomic<bool> fifo_ok{true};

  std::vector<std::jthread> threads;
  for (std::uint32_t p = 0; p < producers; ++p) {
    threads.emplace_back([&, p] {
      std::uint64_t local = 0;
      for (std::uint64_t i = 0; i < per_producer; ++i) {
        const Item it{p, first_seq + i};  // unsigned wrap is defined
        while (!q.try_push(it)) { std::this_thread::yield(); }
        local += it.seq * (p + 1U);
      }
      sum_in.fetch_add(local, std::memory_order_relaxed);  // joined before read
    });
  }
  for (std::uint32_t c = 0; c < consumers; ++c) {
    threads.emplace_back([&] {
      // Distance from first_seq of the last item seen from each producer, plus one.
      std::vector<std::uint64_t> next(producers, 0);
      std::uint64_t local = 0;
      while (popped.load(std::memory_order_relaxed) < producers * per_producer) {
        const auto it = q.try_pop();
        if (!it) { std::this_thread::yield(); continue; }
        const std::uint64_t dist = it->seq - first_seq;  // wrap-safe distance
        if (dist < next[it->producer]) { fifo_ok.store(false, std::memory_order_relaxed); }
        next[it->producer] = dist + 1;
        local += it->seq * (it->producer + 1U);
        popped.fetch_add(1, std::memory_order_relaxed);
      }
      sum_out.fetch_add(local, std::memory_order_relaxed);
    });
  }
  threads.clear();  // join all

  const bool conserved = popped.load(std::memory_order_relaxed) == producers * per_producer;
  const bool checksum = sum_in.load(std::memory_order_relaxed) == sum_out.load(std::memory_order_relaxed);
  const bool empty = !q.try_pop().has_value();
  const bool ok = conserved && checksum && empty && fifo_ok.load(std::memory_order_relaxed);
  std::printf("conserved=%d checksum=%d empty=%d fifo=%d\n", conserved, checksum, empty,
              fifo_ok.load(std::memory_order_relaxed));
  return ok ? 0 : 1;
}
```

Passes under ASan+UBSan and TSan with both compilers. How it goes wrong: an oracle that only checks the total sum passes a queue that swaps two elements.

## Fault injection

Shipped: [`tests/stress/chaos_backend.hpp`](../../tests/stress/chaos_backend.hpp) is the native backend plus seeded yields, spins, sleeps, spurious wakes, weak-CAS failures and a jumping clock, plugged in through the backend seam ([11](11-cpp23-craft.md)). It shares no state between threads: an injector that synchronises threads hides the bugs it looks for.

| Fault | How | Catches |
|---|---|---|
| Yield points | Chaos backend, between atomic steps | Windows a fast machine never opens |
| Stalled thread | A thread stops between claim and hand-off, or after any step (`progress_test.cpp`) | The default ring is mutex-free, `policy::lock_free` is lock-free ([06](06-progress-and-reclamation.md)), as test results |
| Signals (not built) | `pthread_kill` with a handler that pushes or pops | Reentrancy |
| Oversubscription | More threads than cores | Preemption inside critical windows |
| Allocation failure | Failing allocator at construction | Constructor cleanup |
| One queue, two shared libraries | Portable parking with hidden visibility ([`shared_park_test.cpp`](../../tests/unit/shared_park_test.cpp)) | A sleeper in one library that a push, pop or close in the other never wakes |

## Deterministic schedule testing

Shipped: [`tests/sim`](../../tests/sim/sim_test.cpp). The threads of a program are fibers of one real thread; every atomic operation, element access and allocation is one step, and a seeded scheduler picks who takes the next one. Sequentially consistent: it finds wrong interleavings, the model checker finds wrong orderings.

| Part | What it does |
|---|---|
| Random programs | Every queue type, `sharded_queue` over `policy::lock_free` included: 1 to 3 producers and consumers with try, bulk (waiting batches too), timed and blocking calls, stop requests and `close` |
| Stop token | The simulator's own ([`stop.hpp`](../../tests/sim/stop.hpp)): `std::stop_callback` knows its thread, and all simulated threads are one |
| Elastic cells | Segments of 1 to 8 slots; a heap that refuses requests at random and takes slot pages back, whose sequences then read as zero or as before |
| Schedules | Half uniform, half by random priorities with change points early or late, as PCT below. Threads also stop, at a random step or right after a read-modify-write, until nobody else can run, and go on one at a time |
| Futex | Wakes for nothing now and then; a timed sleeper may report its deadline and still have taken the wake |
| Sleeper oracle | When every thread is asleep or done, each sleeper's call is tried on its own handle. One that would return has lost its wake; so has a sleeper whose stop was requested |
| At rest | With nobody in a call `empty` and `full` have no excuse: the main thread fills the queue, pops some, fills it again. This judges the floor of the elastic queue |
| History | Patterns no legal history has, then the checker of [Linearizability](#linearizability) wherever an answer needs its licence, with the clock of the simulation. In a sharded queue each shard answers for itself |
| Scenarios | A fixed handful of calls under random schedules, for a bug that random programs almost never write. `!` marks a call to stop in |
| Self-test | A machine that loses wakes, a notify left out, wrong histories written by hand: each must be found |

`MPMC_SEED` repeats a run, `MPMC_SIM_PROGRAM` one program or schedule, `MPMC_SIM_RUNS` sets the count. A count proves nothing until the bug has been seen at a known rate: one scenario failed once in 600,000 schedules and ran 600,000, so it missed its bug one time in three. Stops after a read-modify-write took a lost wake in segment creation from 1 in 43,000 schedules to 1 in 520 (2026-12-29).

Elsewhere:

| Tool | Idea | Limit |
|---|---|---|
| [Relacy](https://github.com/dvyukov/relacy) | Header-only; replaces `std::atomic` with `rl::atomic`, runs random or exhaustive schedules, described as a verifier "for relaxed memory models" | Code must be templated on the atomics provider. Its `fakestd` header override "may not work as compilers and standard library implementations evolve" |
| [Loom](https://github.com/tokio-rs/loom), [Shuttle](https://github.com/awslabs/shuttle), [Coyote](https://github.com/microsoft/coyote) | Rust and .NET: an atomics shim plus a controlled scheduler | The in-repo checker is the same design |
| PCT scheduling | Random priorities with d change points; probabilistic bound on finding depth-d bugs ([Burckhardt et al. 2010](https://doi.org/10.1145/1736020.1736040)) | The idea is in `tests/sim`; the bound is not claimed there |
| [rr chaos mode](https://robert.ocallahan.org/2016/02/introducing-rr-chaos-mode.html) | Random priorities and timeslices, then replay the failure exactly | rr runs threads one at a time; no weak-memory effects |

## Model checking

**Primary checker: the in-repo one**, [`tests/model/checker/`](../../tests/model/checker). It runs the shipped headers through the backend seam, needs no extra toolchain, and each surviving or unchecked ordering mutant is listed with its reason in [05](05-memory-model.md).

`mc::check` explores every execution graph once (stateless DPOR; idea cited in [`search.hpp`](../../tests/model/checker/search.hpp): Kokologiannakis et al., POPL 2022; code is ours). `mc::sample` draws random executions for programs too large to exhaust; a failure prints a schedule that `mc::replay` repeats.

| Explores | Detail |
|---|---|
| Every write a read may return, and every place a write may take in modification order | As coherence and happens-before allow |
| Release/acquire, release sequences through RMWs, one total order of `seq_cst` operations | C++20 |
| Futex park and unpark; which sleepers a wake picks | |
| Atomics and cells that a thread makes, in memory from `mc::allocator` | Construction and freeing are plain writes: a use that the construction does not happen before is a data race, relaxed loads included. A use after the free is a lifetime error |
| Weak-CAS failure, spurious wake, slow spin pauses, an allocator that refuses | Only up to the per-thread bounds a test sets (default 0) |
| Reports | assertion, data race on a cell or with a construction, lifetime error, deadlock (lost wakeup), livelock |

| Approximates | Effect |
|---|---|
| No load buffering: sequenced-before plus reads-from is acyclic | A bug that needs LB (Armv8 and POWER may show it for relaxed code) is **not** found |
| No fences | The backend contract has none |
| A stale value can be read for ever; runs that spin on one are discarded | Over-approximates, then drops |
| Time is not modelled | A deadline may pass at any moment |
| Freed memory is not handed out again within a run | An ABA on addresses is **not** found |
| Plain members are not seen | The atomics constructed beside them stand for them |
| At most 8 threads, 250 events a thread | Small programs only |

"Proved" means: this program, at this size, under this model. The checker is itself tested: litmus tests (`litmus_test.cpp`), seeded bugs (`detection_test.cpp`), replay and random sampling (`sampling_test.cpp`), and the search against two brute-force enumerations (`differential_test.cpp`). x86-64 and AArch64 only; skipped under TSan and RTSan (it switches stacks by hand).

**A lost wakeup that nobody thought of has no program either.** [`wake_hunt_test.cpp`](../../tests/model/wake_hunt_test.cpp) draws programs of claims that are handed over late, sleepers, thieves, closes, deadlines and stop requests, over the ring, the elastic queue, the lock-free core and the sharded queue, and samples each. With a fixed seed it finds the wake without its mark and the leave without its acquire after 19 programs; with the seed of a gate run and the dozen programs a queue gets there, on some days. It does not find the spare that is put back untold: [07-waiting.md](07-waiting.md#no-lost-wakeup-the-proof).

**A missing ordering that nobody thought of has no program and no mutant.** For one rule of the elastic queue, `full` only where room was missing, [`elastic_differential_test.cpp`](../../tests/model/elastic_differential_test.cpp) goes through small programs by itself: each runs with `seq_cst` at every operation and with the shipped orders, and what only the second refuses lacks an edge. It found three that a review had not (2026-12-29), and it goes red on the headers of v0.2.0. It says nothing about larger programs, nor about a refusal that `seq_cst` allows too.

Programs of their own:

| File | Checks |
|---|---|
| [`stop_test.cpp`](../../tests/model/stop_test.cpp) | A stop against a wait under `park`, `spin_then_park` and `spin`: nobody sleeps through it, no other sleeper loses a wake, no element is lost. Each step removed (interrupt, its wake-all, the epoch orders) must be caught |
| [`batch_programs.hpp`](../../tests/model/batch_programs.hpp), with `batch_test.cpp`, `elastic_batch_test.cpp`, `sharded_batch_test.cpp` | A run handed over with plain stores and one look, against sleepers on both sides: the ring, the elastic segment, the sharded ends. `woken_by_an_older_bump` and its mirror have six threads: sampled, never exhausted |
| [`scq_batch_test.cpp`](../../tests/model/scq_batch_test.cpp) | The chunks of the lock-free core: order, close in the middle, a refused chunk, `take_all` alone. The larger ones are sampled |
| [`elastic_tenure.hpp`](../../tests/model/elastic_tenure.hpp) | A thread holding the ref of an earlier tenure of a segment claims only in that tenure, up to the claim. Used by `elastic_reuse_test.cpp` and the elastic mutants. Not covered: what a late producer does to grow afterwards |

External checkers, as a second opinion (none run here):

| Tool | Checks | Notes |
|---|---|---|
| [GenMC](https://github.com/MPI-SWS/genmc) | C/C++ via LLVM IR under SC, TSO, RA, RC11, IMM | Supports LLVM 19 to 22 per its README |
| [Nidhugg](https://github.com/nidhugg/nidhugg) | SC, TSO, PSO, POWER, ARM; pthreads | README: LLVM 8 to 19; ARM and POWER models unavailable from LLVM 15 |
| [Dartagnan](https://github.com/hernanponcedeleon/Dat3M) | Bounded; `.cat` models incl. `rc11`, `aarch64` | result UNKNOWN means the bound was too small |
| [herd7 / litmus7](https://github.com/herd/herdtools7) | Litmus tests against a model or on hardware | For the 4-line core of an ordering argument |
| [TLA+ / PlusCal](https://lamport.azurewebsites.net/tla/tla.html), [Spin](https://spinroot.com/spin/whatispin.html) | Design under interleaving semantics: I1, I2, progress | No weak memory. Use before writing code ([03-algorithms.md](03-algorithms.md)) |

A model checker is not a substitute for stress: it verifies the program you wrote, at the size you chose.

## Linearizability

Shipped: [`tests/stress/linearize.hpp`](../../tests/stress/linearize.hpp), Wing-Gong with Lowe's state cache for a bounded closable FIFO. The pops of a history say in which order the elements went in, so an order of overlapping pushes that contradicts them is dropped at the push. Without that rule the checker gave up on a history of 5 threads in CI; with it the largest of 900,000 random histories took 2,178 states, and both versions agreed wherever the old one decided (2026-12-29). An undecided history fails the test and is printed. Its one licence over a strict queue, "not ready": `empty` while the push of the oldest element is in flight, `full` while the pop that frees the needed slot is in flight.

- Definition: [Herlihy and Wing 1990](https://doi.org/10.1145/78969.78972). General checkers: Wing-Gong search ([1993](https://doi.org/10.1006/jpdc.1993.1015)), improved by [Lowe 2017](https://doi.org/10.1002/cpe.3928); tools [Porcupine](https://github.com/anishathalye/porcupine) (Go), [Lincheck](https://github.com/JetBrains/lincheck) (JVM). They take a timestamped history, so C++ can log and check offline.
- General checking is exponential in the worst case. Keep histories short (under about 20 operations per thread, hypothesis) and many.
- Cheap queue-specific checks cover most bugs: the stress oracle above, plus "a pop that returned empty must overlap no interval in which the queue was provably non-empty" from logged invoke/response timestamps.
- Pitfall: timestamps taken with a shared atomic counter add synchronisation that hides the bug. Use per-thread `rdtsc`-style clocks and treat near-ties as concurrent.
- Pitfall: a call that has returned is not yet visible. C++ gives no bound for a store to reach another core, and a paused core keeps the ones in its buffer. Measured 2026-12-28 on GitHub-hosted runners (virtual, 4 CPUs, unpinned, no queue in the program, 5 minutes each, `g++-15 -O3`): old values still loaded up to 14 us after the store on x86-64 (Xeon 6975P-C, EPYC 9V74) and 3 us on Neoverse N2, and in all 6,210 cases over 2 us the storing thread stood still meanwhile. A second run had 3,018 such cases and 2 exceptions, both on one Xeon: in the one whose record was kept, two cores' clocks disagreed by 9 us. So [`rounds.hpp`](../../tests/stress/rounds.hpp) takes a call as over once its own thread's clock shows that it ran on.

## Ordering mutation

[`tests/model/mutation_test.cpp`](../../tests/model/mutation_test.cpp) (`scq_`, `sharded_`, `elastic_` and `elastic_create_mutation_test.cpp` for the newer queues): every member of the orders structs is weakened one step (`seq_cst` to `acquire`, `release` or `acq_rel`; others to `relaxed`) through the orders seam, and a small set of model programs must fail. Also mutated: publish before construct, `closed` without its edge, no recheck, no wake chain. A header `memory_order` constant without a mutant fails the suite.

A surviving mutant means: the order is stronger than needed (weaken it, or argue it in the test and in [05](05-memory-model.md)), or the programs are blind there (add one). Results per member: [05](05-memory-model.md), [07](07-waiting.md#eventcount). TSan is not used to judge mutants: it cannot tell `seq_cst` from `acq_rel`.

## Weak-memory hardware and QEMU

- x86 is TSO: a missing `acquire`/`release` usually still works. Run the stress tier on real AArch64 (CI runner or a small board).
- QEMU user-mode AArch64 on an x86 host does not help: the guest runs on the host's stronger ordering ([QEMU multi-thread TCG notes](https://www.qemu.org/docs/master/devel/multi-thread-tcg.html)). It tests the Arm build, not Arm memory behaviour.
- The same holds for RISC-V, POWER, s390x and 32-bit Arm, run by hand on 2027-01-02 ([platform table](../stability.md#platforms)). A green run there says: it builds, atomics have the right width, parking works, layout and byte order are right. It says nothing about orderings.
- To repeat it on Ubuntu 26.04 (`g++-15-riscv64-linux-gnu`, `qemu-user`): `cmake -S . -B build -G Ninja -D CMAKE_SYSTEM_NAME=Linux -D CMAKE_SYSTEM_PROCESSOR=riscv64 -D CMAKE_CXX_COMPILER=riscv64-linux-gnu-g++-15 -D MPMC_TEST_LAUNCHER=qemu-riscv64 -D CMAKE_CROSSCOMPILING_EMULATOR=qemu-riscv64`, build, then `QEMU_LD_PREFIX=/usr/riscv64-linux-gnu MPMC_STRESS_SCALE=0.1 ctest --test-dir build -LE 'compile-fail|consumer'`.
- Red under `qemu-user` 10.2 and not a bug: `stress_broken_rings` (starts itself again, and the host cannot execute the file), `c_api_memory_test` (no `PR_SET_THP_DISABLE`), and parts of `memory_mapping_test`, `memory_allocator_test`, `memory_alloc_count_test` and `memory_queue_test` (`MADV_POPULATE_WRITE` answers 0 and does nothing, and `/proc/self/statm` counts the emulator's own memory).

## Coverage

`clang++ -fprofile-instr-generate -fcoverage-mapping` (`-fcoverage-mcdc` accepted on 22) or `g++ --coverage` (`-fcondition-coverage` accepted on 16). Here: `bun scripts/test.ts coverage unit` prints a table and writes HTML. Line coverage of a retry loop says nothing about interleavings; use it only to find untested branches (full, closed, wrap).

## CI tiers

Source: [`.github/workflows/ci.yml`](../../.github/workflows/ci.yml).

| When | Contents |
|---|---|
| Every PR | Repo checks and snippets (x86-64, arm64); `dev` and `release` builds on GCC 14, GCC 15, Clang 20, Clang 22, arm64 included; ASan+UBSan; TSan; model and mutation; clang-tidy; release rehearsal |
| main, tags, weekly; PRs touching platform code or CI | macOS arm64, libc++, [Windows](#windows); musl and 32 bits in one build ([`tests/ports/alpine.sh`](../../tests/ports/alpine.sh)) |
| main, tags, weekly; PRs touching packaging, install rules, release code or CI | vcpkg and Conan package routes |
| Not on PRs | Valgrind, long stress (x86-64, arm64), TSan arm64, long fuzz |

### Windows

As of 2026-12: Windows Server 2025, x64 only, MSVC 19.52. Graded like macOS.

| Runs | Does not run |
|---|---|
| Tests labelled `unit`, `stress` and `fuzz`: the queues, waiting on `WaitOnAddress` and on the portable path, mapped memory, the C interface, a replay of the fuzz corpus | Model checker, mutants, simulator: their stack switch is not written for Windows |
| The release rehearsal: the single header and the amalgamated C source with `cl /sdl`; FetchContent; the prebuilt C library through `find_package`, with plain `cl`, and loaded by Bun, whose Workers share a queue | Tests that `fork` (misuse caught at run time) or need pthreads (C threads); `compile-fail` and `consumer`, which pass GCC's flags; sanitizers, Valgrind, the search for new fuzz inputs |

So nothing there can see a weak ordering: x86 hides it. That proof is the model checker's, TSan's and Arm's, on the same headers.
