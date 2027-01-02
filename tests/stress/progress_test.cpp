// What one stopped thread does to the others.
//
// The default ring is mutex-free, not lock-free (docs/idea/06-progress-and-reclamation.md): a
// thread that stops between its claim and its hand-off stops the other side at that ticket. These
// tests state it as fact, step by step. A lock-free ring is added with `lock_free = true` and must
// then have no such step.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string_view>
#include <type_traits>

#include "chaos_backend.hpp"
#include "payload.hpp"
#include "queues.hpp"
#include "scale.hpp"
#include "stalled.hpp"
#include "support/check.hpp"

namespace {

namespace policy = mpmc::policy;
using stress::chaotic;
using stress::status;
using stress::tracked;
using stress::wide;

template <class Q>
void progress(std::string_view subject, bool lock_free) {
  for (const bool in_push : {true, false}) {
    const stress::stall_report r = stress::stall_everywhere<Q>(in_push);
    std::printf("     %-18.*s %s of %u steps, others stop at:", static_cast<int>(subject.size()),
                subject.data(), in_push ? "push" : "pop ", r.steps);
    for (const std::uint32_t step : r.blocked_at) std::printf(" %u", step);
    std::printf("%s\n", r.blocked_at.empty() ? " none" : "");
    MPMC_CHECK(r.steps != 0);
    MPMC_CHECK(r.recovered);
    MPMC_CHECK_EQ(r.blocked_at.empty(), lock_free);
    // Before its claim a thread owns nothing, and its last step may be the hand-off.
    MPMC_CHECK(r.blocked_at.empty() || r.blocked_at.front() != 0);
    // Claim to hand-off is one window, not several.
    MPMC_CHECK(r.blocked_at.empty() ||
               r.blocked_at.back() - r.blocked_at.front() + 1 == r.blocked_at.size());
  }
}

TEST("a thread stopped at any step: the default ring") {
  progress<chaotic<wide, policy::no_wait>>("no_wait", false);
  progress<chaotic<tracked>>("spin_then_park", false);
}

// The same script on the lock-free core: no step of a push or a pop stops the others.
TEST("a thread stopped at any step: policy::lock_free") {
  using policy::lock_free;
  progress<chaotic<wide, lock_free, policy::no_wait>>("lock_free no_wait", true);
  progress<chaotic<tracked, lock_free>>("lock_free", true);
  progress<chaotic<wide, lock_free, policy::padded, policy::park>>("lock_free park", true);
}

// A bulk call is chunks of up to 16 elements, each one claim (detail/scq_chunk.hpp). Stopped at
// any step of one, a thread keeps the slots of its chunk, here two of four, and the others go on
// with the rest.
TEST("a thread stopped at any step of a bulk call: policy::lock_free") {
  using policy::lock_free;
  const auto chunk = []<class Q>(std::type_identity<Q>, std::string_view subject) {
    for (const bool in_push : {true, false}) {
      const stress::stall_report r = stress::stall_everywhere<Q>(in_push, 2);
      std::printf("     %-18.*s bulk %s of %u steps, others stop at:%s\n",
                  static_cast<int>(subject.size()), subject.data(), in_push ? "push" : "pop ",
                  r.steps, r.blocked_at.empty() ? " none" : " some");
      MPMC_CHECK(r.steps != 0);
      MPMC_CHECK(r.recovered);
      MPMC_CHECK(r.blocked_at.empty());
    }
  };
  chunk(std::type_identity<chaotic<wide, lock_free, policy::no_wait>>{}, "lock_free no_wait");
  chunk(std::type_identity<chaotic<tracked, lock_free, policy::park>>{}, "lock_free park");
}

TEST("a stalled producer blocks consumers, not producers, until it resumes") {
  chaotic<wide> q{4};
  {
    const stress::stalled_thread first{
        stress::at(stress::chaos::site::construct),
        [&] { MPMC_CHECK_EQ(q.try_push(stress::numbered<wide>(0)), status::ok); }};
    MPMC_CHECK(first.held());
    for (std::uint64_t n = 1; n < 4; ++n) {
      MPMC_CHECK_EQ(q.try_push(stress::numbered<wide>(n)), status::ok);
    }
    MPMC_CHECK_EQ(q.try_push(stress::numbered<wide>(4)), status::full);
    for (int i = 0; i < 100; ++i) MPMC_CHECK_EQ(q.try_pop().error(), status::empty);
  }
  for (std::uint64_t n = 0; n < 4; ++n) {
    const auto v = q.try_pop();
    if (MPMC_CHECK(v.has_value())) MPMC_CHECK_EQ(v->id().seq, n);
  }
}
TEST("a stalled consumer blocks producers at its slot, not other consumers") {
  chaotic<wide> q{2};
  MPMC_CHECK_EQ(q.try_push(stress::numbered<wide>(0)), status::ok);
  MPMC_CHECK_EQ(q.try_push(stress::numbered<wide>(1)), status::ok);
  {
    const stress::stalled_thread first{stress::at(stress::chaos::site::take),
                                       [&] { MPMC_CHECK(q.try_pop().has_value()); }};
    MPMC_CHECK(first.held());
    const auto second = q.try_pop();
    if (MPMC_CHECK(second.has_value())) MPMC_CHECK_EQ(second->id().seq, 1U);
    for (int i = 0; i < 100; ++i) {
      MPMC_CHECK_EQ(q.try_push(stress::numbered<wide>(2)), status::full);
    }
  }
  MPMC_CHECK_EQ(q.try_push(stress::numbered<wide>(2)), status::ok);
}

// Lost wake-ups here end in the watchdog's report, not in a failed check.
template <class Q>
void sleepers_wake(std::string_view subject) {
  MPMC_CHECK(stress::one_publish_frees_many<Q>(subject));
  MPMC_CHECK(stress::one_release_frees_many<Q>(subject));
  MPMC_CHECK(stress::closed_reaches_everyone<Q>(subject));
}
TEST("one hand-off wakes every sleeper it can serve") {
  for (std::uint64_t i = 0, n = stress::scaled(40); i < n; ++i) {
    sleepers_wake<chaotic<tracked, policy::park>>("park");
    sleepers_wake<chaotic<wide, policy::spin_then_park>>("spin_then_park");
  }
}

}  // namespace
