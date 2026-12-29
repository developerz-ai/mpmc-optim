// A simulated machine for random schedules: the threads of a program are fibers of one real
// thread, every atomic operation is one step, and the scheduler picks who takes the next one.
// Sequentially consistent only: what it finds is a wrong interleaving, never a weak-memory
// reordering (that is the model checker, tests/model). What it adds to the model checker is
// size: six threads, hundreds of operations, blocking and timed calls, threads that stop for
// long at any step, millions of programs.
//
// A run is repeatable from its seed. The library is entered through detail::use_backend only.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <new>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "model/checker/fiber.hpp"
#include "mpmc/detail/park.hpp"
#include "mpmc/status.hpp"

namespace sim {

// splitmix64: the whole run follows from one seed.
struct rng {
  std::uint64_t state = 1;
  std::uint64_t next() noexcept {
    std::uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
    return z ^ (z >> 31);
  }
  std::uint64_t below(std::uint64_t n) noexcept { return next() % n; }
  bool one_in(std::uint64_t n) noexcept { return below(n) == 0; }
};

enum class state : std::uint8_t { unused, runnable, parked, stopped, done };
enum class side : std::uint8_t { none, producer, consumer };

inline constexpr std::uint64_t never = ~std::uint64_t{0};

struct thread {
  state now = state::unused;
  const void* word = nullptr;  // the futex word it sleeps on
  bool timed = false;
  bool timed_out = false;
  std::int64_t deadline = 0;
  std::uint64_t steps = 0;
  std::uint64_t rmws = 0;  // read-modify-writes among them
  // Where it stops until nobody else can run: before that step, or right after that
  // read-modify-write.
  std::uint64_t stop_at_step = never;
  std::uint64_t stop_after_rmw = never;
  bool stops_once_woken = false;  // draws such a place when its next sleep ends
  std::uint64_t priority = 0;
  // The blocking call it is in, and the same call in its try form on the same handle: what the
  // sleeper oracle asks when the thread is asleep.
  side waits = side::none;
  std::function<mpmc::status()> probe;
};

// The machine's heap, for a queue that allocates through memory.hpp.
struct heap {
  std::uint64_t refuse_one_in = 0;  // of the requests; 0: refuses none
  bool discards = false;            // takes slot pages back (detail/reclaim.hpp)
  std::uint64_t refused = 0;        // requests it refused so far
  std::size_t arrays = 0;           // slot arrays that exist or are being asked for
  std::size_t most_arrays = 0;
};

// What a failed run leaves behind: its threads stand still inside a queue, so nothing of it is
// destroyed. Kept where leak checkers see it, as some runs fail on purpose.
inline void abandon(const void* queue) {
  static auto* const all = new std::vector<const void*>;
  all->push_back(queue);
}

class world {
 public:
  static constexpr int max_threads = 8;
  static world& the() noexcept {
    static world w;
    return w;
  }

  rng random;
  std::uint64_t time = 0;     // steps taken: the clock of a history
  std::int64_t clock_us = 0;  // the clock of deadlines: one microsecond a step
  std::array<thread, max_threads> threads;
  heap memory;

  // A new program: `count` threads to be given bodies, schedule drawn from `seed`.
  void reset(std::uint64_t seed) {
    random.state = seed;
    seed_ = seed;
    time = 0;
    clock_us = 0;
    count_ = 0;
    current_ = -1;
    memory = {};
    failure_.clear();
    recent_at_ = 0;
    recent_.fill({});
    static constexpr std::uint64_t bursts[] = {1, 2, 5, 20, 100, 600};
    burst_most_ = bursts[random.below(std::size(bursts))];
    burst_ = 0;
    // Half the runs: the thread of highest priority runs, and at a few random steps the running
    // one drops below all others (Burckhardt et al., "A randomized scheduler with probabilistic
    // guarantees of finding bugs", ASPLOS 2010). It reaches orderings of several particular
    // steps that uniform switching meets once in millions of runs.
    by_priority_ = random.one_in(2);
    lowest_ = 1'000'000;
    static constexpr std::uint64_t shares[] = {0, 50, 100, 100};
    stops_after_rmw_ = shares[random.below(std::size(shares))];
    while (fibers_.size() < max_threads) fibers_.emplace_back(&entry);
  }
  int spawn(std::function<void()> body) {
    const int id = count_++;
    threads[idx(id)] = {};
    threads[idx(id)].now = state::runnable;
    threads[idx(id)].priority = 2'000'000 + random.below(1'000'000);
    bodies_[idx(id)] = std::move(body);
    fibers_[idx(id)].restart();
    return id;
  }
  // After the last spawn. With `stops` half the threads stop once, somewhere, until nobody else
  // can run.
  void begin(bool stops) {
    // The drops are drawn from the next 25 to 1600 steps: a handful of calls is over long
    // before a late one.
    const std::uint64_t span = std::uint64_t{25} << random.below(7);
    for (std::uint64_t& at : drops_) at = time + 1 + random.below(span);
    for (int i = 0; i < count_; ++i) {
      if (stops && random.one_in(2)) place_stop(threads[idx(i)]);
    }
  }
  // A place for `t` to stop at, near more often than far. Either any step, or right after a
  // read-modify-write: a claim, a count or a link has just been made, and what must follow it
  // has not. There are few of those, many bugs need two or three threads caught in one, and a
  // random step is seldom one of them.
  void place_stop(thread& t) noexcept {
    const std::uint64_t scale = random.below(5);
    if (random.below(100) < stops_after_rmw_) {
      t.stop_after_rmw = t.rmws + 1 + random.below(std::uint64_t{1} << scale);
    } else {
      t.stop_at_step = t.steps + 1 + random.below(std::uint64_t{8} << scale);
    }
  }
  // Main thread: runs the fibers until none can go on. A thread that was stopped goes on when
  // everybody else is asleep, done or stopped.
  void run() {
    if (failed()) return;
    for (int next; (next = choose()) >= 0 || release_one();) {
      if (next >= 0) switch_to(next);
      if (failed()) return;
    }
  }
  [[nodiscard]] int self() const noexcept { return current_; }
  [[nodiscard]] int size() const noexcept { return count_; }
  [[nodiscard]] thread& me() noexcept { return threads[idx(current_)]; }
  [[nodiscard]] int count(state s) const noexcept {
    int n = 0;
    for (int i = 0; i < count_; ++i) n += threads[idx(i)].now == s;
    return n;
  }

  // The first failure of the run. In a fiber it ends the run: the fibers are abandoned where
  // they stand, so their bodies own no memory.
  void fail(std::string what) {
    if (failure_.empty()) failure_ = std::move(what) + "\n  last steps:" + recent();
    time = 0;  // the threads are abandoned: no second verdict
    if (current_ >= 0) switch_to(-1);
  }
  [[nodiscard]] bool failed() const noexcept { return !failure_.empty(); }
  [[nodiscard]] const std::string& failure() const noexcept { return failure_; }

  // --- Called by the backend, on a fiber or on the main thread -----------------------------------

  void step(char what) {
    tick();
    note(what);
    if (current_ < 0) return;
    thread& t = me();
    const bool stops = ++t.steps >= t.stop_at_step || t.rmws >= t.stop_after_rmw;
    if (what == 'c' || what == 'x') ++t.rmws;
    if (stops) {
      t.stop_at_step = t.stop_after_rmw = never;
      t.now = state::stopped;
      reschedule();
    } else if (by_priority_) {
      if (std::ranges::find(drops_, time) != drops_.end()) t.priority = --lowest_;
      reschedule();
    } else {
      if (burst_ != 0) --burst_;
      if (burst_ == 0) reschedule();
    }
  }
  // A thread that spins waits for another one: it goes behind all of them.
  void relax() {
    tick();
    if (current_ < 0) return;
    me().priority = --lowest_;
    reschedule();
  }
  // After the step in which the caller compared the futex word and found it unchanged. False:
  // the deadline passed. It may have taken a wake all the same: unpark().
  bool sleep(const void* word, bool timed, std::int64_t deadline) {
    if (current_ < 0) {
      fail("the main thread went to sleep");
      return true;
    }
    thread& t = me();
    t.now = state::parked;
    t.word = word;
    t.timed = timed;
    t.timed_out = false;
    t.deadline = deadline;
    reschedule();
    return !t.timed_out;
  }
  void unpark(const void* word, std::uint32_t most) {
    step('w');
    std::array<int, max_threads> asleep{};
    std::size_t n = 0;
    for (int i = 0; i < count_; ++i) {
      if (threads[idx(i)].now == state::parked && threads[idx(i)].word == word) asleep[n++] = i;
    }
    for (; most != 0 && n != 0; --most) {
      const std::size_t pick = random.below(n);
      thread& t = threads[idx(asleep[pick])];
      asleep[pick] = asleep[--n];
      if (t.timed && random.one_in(4)) {  // time passes, and it reports that instead
        clock_us = std::max(clock_us, t.deadline);
        t.timed_out = true;
      }
      wake(t);
    }
  }

 private:
  static std::size_t idx(int i) noexcept { return static_cast<std::size_t>(i); }

  // A runnable thread, after waking the timed sleepers whose time has come. With nobody runnable
  // the clock jumps to the next deadline. -1: nobody.
  int choose() {
    std::array<int, max_threads> can{};
    std::size_t n = 0;
    int soonest = -1;
    for (int i = 0; i < count_; ++i) {
      thread& t = threads[idx(i)];
      if (t.now == state::parked && t.timed) {
        if (clock_us >= t.deadline) {
          t.timed_out = true;
          wake(t);
        } else if (soonest < 0 || t.deadline < threads[idx(soonest)].deadline) {
          soonest = i;
        }
      }
      if (t.now == state::runnable) can[n++] = i;
    }
    if (n != 0 && by_priority_) {
      return *std::ranges::max_element(can.begin(), can.begin() + static_cast<std::ptrdiff_t>(n),
                                       {}, [&](int i) { return threads[idx(i)].priority; });
    }
    if (n != 0) return can[random.below(n)];
    if (soonest < 0) return -1;
    clock_us = threads[idx(soonest)].deadline;
    threads[idx(soonest)].timed_out = true;
    wake(threads[idx(soonest)]);
    return soonest;
  }
  void wake(thread& t) noexcept {
    t.now = state::runnable;
    if (std::exchange(t.stops_once_woken, false)) place_stop(t);
  }
  // One stopped thread goes on, and may stop again. Only one: what the others have begun stays
  // half done around it. False: nobody is stopped.
  bool release_one() noexcept {
    std::array<int, max_threads> stopped{};
    std::size_t n = 0;
    for (int i = 0; i < count_; ++i) {
      if (threads[idx(i)].now == state::stopped) stopped[n++] = i;
    }
    if (n == 0) return false;
    thread& t = threads[idx(stopped[random.below(n)])];
    t.now = state::runnable;
    if (random.one_in(2)) place_stop(t);
    return true;
  }
  void reschedule() {
    burst_ = 1 + random.below(burst_most_);
    const int next = choose();
    switch_to(next);  // -1: back to the main thread, which releases a stopped one or ends the run
  }
  void switch_to(int next) {
    const int from = current_;
    if (next == from) return;
    current_ = next;
    mc::detail::fiber& a = from < 0 ? main_ : fibers_[idx(from)];
    mc::detail::fiber& b = next < 0 ? main_ : fibers_[idx(next)];
    b.resume_from(a);
  }
  // No program here needs a hundredth of this many steps.
  void tick() {
    ++time;
    ++clock_us;
    if (time < 4'000'000) return;
    if (current_ >= 0) return fail("no end after four million steps: a livelock");
    std::fprintf(stderr, "sim: the main thread spins for ever, seed %llu\n",
                 static_cast<unsigned long long>(seed_));
    std::abort();
  }
  static void entry() {
    world& w = the();
    w.fibers_[idx(w.current_)].arrived();
    w.bodies_[idx(w.current_)]();
    w.me().now = state::done;
    w.switch_to(w.choose());
    std::abort();  // a thread that is done is never resumed
  }

  struct seen {
    std::int8_t thread = 0;
    char what = 0;
  };
  void note(char what) noexcept {
    recent_[recent_at_++ % recent_.size()] = {static_cast<std::int8_t>(current_), what};
  }
  // Oldest first. l load, s store, c compare-exchange, x other read-modify-write, e element,
  // z park, w unpark, a allocation. M is the main thread.
  [[nodiscard]] std::string recent() const {
    std::string out;
    for (std::size_t i = 0; i < recent_.size(); ++i) {
      const seen& s = recent_[(recent_at_ + i) % recent_.size()];
      if (s.what == 0) continue;
      out += ' ';
      out += s.thread < 0 ? std::string("M") : std::to_string(s.thread);
      out += s.what;
    }
    return out;
  }

  std::uint64_t seed_ = 0;
  int count_ = 0;
  int current_ = -1;  // -1: the main thread
  std::uint64_t burst_ = 0;
  std::uint64_t burst_most_ = 1;
  bool by_priority_ = false;
  std::uint64_t lowest_ = 0;
  std::uint64_t stops_after_rmw_ = 0;     // per cent of the stops
  std::array<std::uint64_t, 6> drops_{};  // the steps at which the running thread drops
  std::string failure_;
  std::array<std::function<void()>, max_threads> bodies_;
  std::vector<mc::detail::fiber> fibers_;
  mc::detail::fiber main_;
  std::array<seen, 48> recent_{};
  std::size_t recent_at_ = 0;
};

}  // namespace sim
