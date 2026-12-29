// What the threads of one simulated program did, and the verdict on it. Every queue is judged
// by what it promises and no more: `rules` says which checks apply. The clock is the machine's,
// so "before" and "in flight" are exact.
//
// Most of it is a list of patterns that no legal history has, each with a name. Where an answer
// needs the licence of tests/stress/linearize.hpp ("not ready"), that checker has the last word.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "mpmc/status.hpp"
#include "stress/linearize.hpp"

namespace sim {

using mpmc::status;

enum class action : std::uint8_t { push, pop, close, other };  // other: a call only this queue has

// One element moved, or one call that moved none. A bulk call is one record per element, all
// with the times of the call. One that moved nothing is one record, of a refusal it stands for.
struct record {
  int thread;
  action what;
  status result;
  int element;  // -1: none
  std::uint64_t invoked, returned;
  bool bulk = false;
};

enum class full_rule : std::uint8_t {
  unchecked,  // sharded: `full` is one shard's, and the test does not know which
  not_ready,  // the capacity is exact, with the licence of linearize.hpp
  floor,      // elastic: as many elements inside as `room` says
};
// Elements that fit: `floor` while no other call is in flight. Each one that is holds back
// `per_call`, and any of them may have closed the last segment before it links the next: one
// element more. More than `capacity` never fit. A push that looks for a segment also holds, while
// it looks, the spares that it found not ready: `per_spare` for each pop that was beside it.
struct room {
  std::size_t floor;
  std::size_t per_call;
  std::size_t capacity;
  std::size_t per_spare = 0;
};
struct rules {
  // False: order per producer only, and `empty` is the sum of what each shard answered.
  bool global_order = true;
  // `empty` needs an instant of the call with nothing certainly inside. If false, one at which
  // the push of the oldest element was in flight will do ("not ready").
  bool exact_empty = false;
  full_rule full = full_rule::not_ready;
};

class history {
  std::vector<record> records_;
  std::vector<int> producer_of_;  // by element

  // An accepted element: the calls that took it in and out.
  struct life {
    int id;
    record in, out;

    [[nodiscard]] bool certainly_inside(std::uint64_t t) const noexcept {
      return in.returned < t && t < out.invoked;
    }
    // FIFO order puts it in front of `other`, by the pushes or by the pops.
    [[nodiscard]] bool before(const life& other) const noexcept {
      return in.returned < other.in.invoked || out.returned < other.out.invoked;
    }
  };

 public:
  int new_element(int producer) {
    producer_of_.push_back(producer);
    return static_cast<int>(producer_of_.size()) - 1;
  }
  void add(const record& o) { records_.push_back(o); }
  // Elements that went in and did not come out. While no call is in flight: what is inside.
  [[nodiscard]] std::size_t inside() const {
    const auto moved = [&](action what) {
      return std::ranges::count_if(records_, [what](const record& o) {
        return o.what == what && o.result == status::ok && o.element >= 0;
      });
    };
    return static_cast<std::size_t>(moved(action::push) - moved(action::pop));
  }

  // Empty, or what is wrong. Call after the queue was closed and drained: every accepted element
  // must have come out.
  [[nodiscard]] std::string verdict(const rules& r, const room& fits) const {
    std::vector<life> lives;
    if (std::string why = conserved(lives); !why.empty()) return why;
    if (std::string why = closed(lives); !why.empty()) return why;
    if (std::string why = ordered(r, lives); !why.empty()) return why;
    bool search = r.full == full_rule::not_ready;
    for (const record& o : records_) {
      if (o.what == action::pop && o.result == status::empty && !strictly_empty(o, lives)) {
        if (r.global_order ? !behind_a_push(o, r, lives) : !empty_per_shard(o, r, lives)) {
          return "empty with an element to take" + at(o);
        }
        search |= r.global_order;
      }
      if (o.what == action::push && o.result == status::full && r.full == full_rule::floor &&
          !may_be_full(o, lives, fits)) {
        return "full with room for the element" + at(o);
      }
    }
    return search ? linearized(r, fits.capacity) : std::string();
  }

  // The last calls, in the order they returned.
  [[nodiscard]] std::string listing(std::size_t most = 40) const {
    std::string out;
    for (std::size_t i = records_.size() > most ? records_.size() - most : 0; i < records_.size();
         ++i) {
      const record& o = records_[i];
      out += "\n    thread " + std::to_string(o.thread) +
             (o.what == action::push    ? " push "
              : o.what == action::pop   ? " pop "
              : o.what == action::close ? " close "
                                        : " other ") +
             (o.element < 0 ? std::string("-") : std::to_string(o.element)) + " " +
             std::string(to_string(o.result)) + " [" + std::to_string(o.invoked) + ", " +
             std::to_string(o.returned) + "]";
    }
    return out;
  }

 private:
  static std::string at(const record& o) {
    return ", thread " + std::to_string(o.thread) + " in [" + std::to_string(o.invoked) + ", " +
           std::to_string(o.returned) + "]";
  }
  // Two calls of different threads that overlap.
  static bool overlap(const record& a, const record& b) noexcept {
    return a.thread != b.thread && a.invoked <= b.returned && b.invoked <= a.returned;
  }

  // Every accepted element came out, once, and nothing else did.
  [[nodiscard]] std::string conserved(std::vector<life>& lives) const {
    const std::size_t n = producer_of_.size();
    std::vector<const record*> pushed(n, nullptr);
    std::vector<const record*> popped(n, nullptr);
    for (const record& o : records_) {
      if (o.result != status::ok || o.element < 0) continue;
      const auto e = static_cast<std::size_t>(o.element);
      if (e >= n) return "a pop returned what nobody pushed";
      const record*& mine = o.what == action::push ? pushed[e] : popped[e];
      if (mine != nullptr) {
        return "an element went in or came out twice: " + std::to_string(o.element);
      }
      mine = &o;
    }
    for (std::size_t e = 0; e < n; ++e) {
      if (popped[e] != nullptr && pushed[e] == nullptr) return "an element came out unaccepted";
      if (pushed[e] == nullptr) continue;
      if (popped[e] == nullptr) return "an accepted element was lost: " + std::to_string(e);
      if (popped[e]->returned < pushed[e]->invoked) return "an element came out before it went in";
      lives.push_back({static_cast<int>(e), *pushed[e], *popped[e]});
    }
    return {};
  }

  [[nodiscard]] std::string closed(const std::vector<life>& lives) const {
    std::uint64_t close_invoked = ~std::uint64_t{0};
    std::uint64_t close_returned = ~std::uint64_t{0};
    for (const record& o : records_) {
      if (o.what != action::close) continue;
      close_invoked = std::min(close_invoked, o.invoked);
      close_returned = std::min(close_returned, o.returned);
    }
    std::uint64_t last_pop = 0;  // the latest begin of a pop that took an element
    for (const life& e : lives) {
      if (e.in.invoked > close_returned) return "a push was accepted after close() had returned";
      last_pop = std::max(last_pop, e.out.invoked);
    }
    for (const record& o : records_) {
      if (o.result != status::closed) continue;
      if (close_invoked > o.returned) return "closed without close" + at(o);
      if (o.what == action::pop && last_pop > o.returned) return "closed, and then an element";
    }
    return {};
  }

  // Whether nothing was certainly inside at some instant of [from, to], counting the elements
  // that `counts` accepts.
  template <class Counts>
  static bool some_instant_without(const std::vector<life>& lives, std::uint64_t from,
                                   std::uint64_t to, Counts counts) {
    // The first instant that no element covers: each one that does moves it to its own end.
    for (bool moved = true; moved && from <= to;) {
      moved = false;
      for (const life& e : lives) {
        if (e.certainly_inside(from) && counts(e)) {
          from = e.out.invoked;
          moved = true;
        }
      }
    }
    return from <= to;
  }
  static bool strictly_empty(const record& o, const std::vector<life>& lives) {
    return some_instant_without(lives, o.invoked, o.returned, [](const life&) { return true; });
  }
  // While the push of some element was in flight and it was not out yet, was it in front of all
  // others? A quick no; a yes is left to the search.
  static bool behind_a_push(const record& o, const rules& r, const std::vector<life>& lives) {
    return !r.exact_empty && std::ranges::any_of(lives, [&](const life& oldest) {
      return overlap(oldest.in, o) &&
             some_instant_without(lives, std::max(o.invoked, oldest.in.invoked),
                                  std::min({o.returned, oldest.in.returned, oldest.out.returned}),
                                  [&](const life& other) { return other.before(oldest); });
    });
  }
  // Each shard answered at a moment of its own: wrong only for an element inside all along,
  // unless one in front of it was not ready.
  static bool empty_per_shard(const record& o, const rules& r, const std::vector<life>& lives) {
    return std::ranges::none_of(lives, [&](const life& e) {
      return e.certainly_inside(o.invoked) && e.certainly_inside(o.returned) &&
             (r.exact_empty || std::ranges::none_of(lives, [&](const life& oldest) {
                return overlap(oldest.in, o) && !e.before(oldest);
              }));
    });
  }

  // The calls of other threads that overlap `o`, close() left out. A bulk call is several records.
  [[nodiscard]] std::vector<const record*> beside(const record& o) const {
    std::vector<const record*> calls;
    for (const record& other : records_) {
      if (!overlap(other, o) || other.what == action::close) continue;
      const bool seen = std::ranges::any_of(calls, [&](const record* c) {
        return c->thread == other.thread && c->invoked == other.invoked;
      });
      if (!seen) calls.push_back(&other);
    }
    return calls;
  }

  [[nodiscard]] bool may_be_full(const record& o, const std::vector<life>& lives,
                                 const room& fits) const {
    std::size_t held_back = 0;
    for (const record* call : beside(o)) {
      held_back += fits.per_call + (held_back == 0 ? 1 : 0);
      if (call->what != action::push) continue;
      const auto pops = std::ranges::count(beside(*call), action::pop, &record::what);
      held_back += static_cast<std::size_t>(pops) * fits.per_spare;
    }
    if (fits.floor <= held_back) return true;
    // Some instant with that many inside or being moved: the count goes up where a push begins.
    const auto enough = [&](std::uint64_t t) {
      const auto held = std::ranges::count_if(
          lives, [t](const life& e) { return e.in.invoked <= t && t <= e.out.returned; });
      return static_cast<std::size_t>(held) >= fits.floor - held_back;
    };
    return enough(o.invoked) || std::ranges::any_of(lives, [&](const life& e) {
             return o.invoked <= e.in.invoked && e.in.invoked <= o.returned && enough(e.in.invoked);
           });
  }

  // The search of tests/stress over the whole history. It gives up on one with too many orders
  // or calls, and then the checks above are the verdict. Without an exact capacity it cannot judge a
  // `full`, nor a bulk push that moved nothing, which may have met one: those are left out, as
  // a refused push changes nothing.
  [[nodiscard]] std::string linearized(const rules& r, std::size_t capacity) const {
    constexpr std::size_t most_states = 4'000;
    constexpr std::size_t main = stress::linearizer::max_threads - 1;
    stress::history h{capacity,
                      r.exact_empty ? stress::contract::per_element : stress::contract::not_ready,
                      0, std::vector<std::vector<stress::operation>>(main + 1)};
    for (const record& o : records_) {
      if (o.what == action::other) continue;
      const bool may_mean_full =
          o.what == action::push && o.result != status::ok && (o.bulk || o.result == status::full);
      if (may_mean_full && r.full != full_rule::not_ready) continue;
      auto& mine = h.threads[std::min(static_cast<std::size_t>(o.thread), main)];
      const auto id = static_cast<std::uint32_t>(o.element);
      if (o.bulk && o.result == status::ok && !mine.empty() && mine.back().invoked == o.invoked) {
        mine.back().elements[mine.back().count++] = id;
        continue;
      }
      stress::operation op{.act = o.what == action::push  ? stress::action::push
                                  : o.what == action::pop ? stress::action::pop
                                                          : stress::action::close,
                           .result = o.result == status::ok      ? stress::outcome::ok
                                     : o.bulk                    ? stress::outcome::nothing
                                     : o.result == status::full  ? stress::outcome::full
                                     : o.result == status::empty ? stress::outcome::empty
                                                                 : stress::outcome::closed,
                           .invoked = o.invoked,
                           .returned = o.returned};
      if (o.result == status::ok && o.element >= 0) op.elements[op.count++] = id;
      if (mine.size() == stress::linearizer::max_ops) return {};
      mine.push_back(op);
    }
    const stress::history single = r.exact_empty ? stress::per_element(h) : std::move(h);
    const stress::check_result found = stress::linearizer(single, most_states).run();
    return found.verdict == stress::check_result::kind::violation ? found.why : std::string();
  }

  [[nodiscard]] std::string ordered(const rules& r, const std::vector<life>& lives) const {
    // One producer's elements reach one consumer in the order they were pushed. The records
    // of one thread are in the order of its calls.
    constexpr std::size_t threads = 64;  // more than any id, the main thread's included
    std::vector<int> last(threads * threads, -1);
    for (const record& o : records_) {
      if (o.what != action::pop || o.result != status::ok || o.element < 0) continue;
      const auto producer =
          static_cast<std::size_t>(producer_of_[static_cast<std::size_t>(o.element)]);
      int& before = last[static_cast<std::size_t>(o.thread) * threads + producer];
      if (o.element < before) return "one producer's elements reached a consumer out of order";
      before = o.element;
    }
    // Across threads: an element pushed, call over, before another's push began is not popped
    // by a call that begins after the other's pop is over.
    std::vector<const life*> by_start;
    for (const life& e : lives) by_start.push_back(&e);
    std::vector<const life*> by_end = by_start;
    std::ranges::sort(by_start, {}, [](const life* e) { return e->in.invoked; });
    std::ranges::sort(by_end, {}, [](const life* e) { return e->in.returned; });
    const auto producer = [&](const life& e) {
      return static_cast<std::size_t>(producer_of_[static_cast<std::size_t>(e.id)]);
    };
    std::size_t next = 0;
    std::uint64_t latest_pop = 0;  // the latest begin of a pop of an element pushed earlier
    std::vector<std::uint64_t> latest_of(threads, 0);
    for (const life* b : by_start) {
      for (; next < by_end.size() && by_end[next]->in.returned < b->in.invoked; ++next) {
        const life& a = *by_end[next];
        latest_pop = std::max(latest_pop, a.out.invoked);
        std::uint64_t& mine = latest_of[producer(a)];
        mine = std::max(mine, a.out.invoked);
      }
      if (b->out.returned < (r.global_order ? latest_pop : latest_of[producer(*b)])) {
        return r.global_order ? "FIFO order broken" : "one producer's order broken";
      }
    }
    return {};
  }
};

}  // namespace sim
