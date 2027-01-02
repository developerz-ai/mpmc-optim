// What the types promise, checked by the compiler: this file passes by compiling.
#include <mpmc/elastic_queue.hpp>
#include <mpmc/queue.hpp>

#if !defined(MPMC_VERSION)
#error "one public header is enough to know the version"
#endif

#include <chrono>
#include <concepts>
#include <iterator>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "support/payload.hpp"

namespace {

namespace policy = mpmc::policy;
using mpmc::queue;
using mpmc::status;

// Policy order and spelled-out defaults do not create a second type.
static_assert(std::same_as<queue<int, policy::padded, policy::no_wait>,
                           queue<int, policy::no_wait, policy::padded>>);
static_assert(std::same_as<queue<int>, queue<int, policy::multi_consumer, policy::spin_then_park,
                                             policy::unchecked, policy::dynamic_capacity>>);
// The default layout depends on the core. It is part of the type, so of the ABI.
static_assert(std::same_as<queue<int>, queue<int, policy::contiguous>>);
static_assert(std::same_as<queue<int, policy::lock_free>,
                           queue<int, policy::interleaved, policy::lock_free>>);
static_assert(!std::same_as<queue<int>, queue<int, policy::interleaved>>);
// With both single roles policy::lock_free does not select the lock-free core, in no queue.
template <class... Ps>
using default_layout_of = mpmc::detail::make_config<Ps...>::layout;
static_assert(std::same_as<default_layout_of<policy::lock_free, policy::single_producer>,
                           policy::interleaved>);
static_assert(std::same_as<default_layout_of<policy::lock_free, policy::single_consumer>,
                           policy::interleaved>);
static_assert(std::same_as<default_layout_of<policy::lock_free, policy::single_producer,
                                             policy::single_consumer>,
                           policy::contiguous>);
static_assert(std::same_as<mpmc::elastic_queue<int, policy::lock_free, policy::single_producer,
                                               policy::single_consumer>,
                           mpmc::elastic_queue<int, policy::contiguous, policy::lock_free,
                                               policy::single_producer, policy::single_consumer>>);

// Other threads hold its address.
static_assert(!std::is_copy_constructible_v<queue<int>> &&
              !std::is_move_constructible_v<queue<int>>);
static_assert(!std::is_copy_assignable_v<queue<int>> && !std::is_move_assignable_v<queue<int>>);

template <class H>
concept movable_not_copyable = std::is_nothrow_move_constructible_v<H> &&
                               !std::is_copy_constructible_v<H> && !std::is_copy_assignable_v<H>;
static_assert(movable_not_copyable<decltype(std::declval<queue<int>&>().producer())>);
static_assert(movable_not_copyable<decltype(std::declval<queue<int>&>().consumer())>);

// A capacity is not implicitly a queue, and each capacity policy has one constructor.
static_assert(!std::is_convertible_v<std::size_t, queue<int>>);
static_assert(std::is_constructible_v<queue<int>, std::size_t>);
static_assert(!std::is_default_constructible_v<queue<int>>);
static_assert(std::is_default_constructible_v<queue<int, policy::static_capacity<8>>>);
static_assert(!std::is_constructible_v<queue<int, policy::static_capacity<8>>, std::size_t>);

// The element requirements.
static_assert(mpmc::element<std::unique_ptr<int>> && mpmc::element<mpmc_test::large>);
static_assert(!mpmc::element<mpmc_test::throwing_move>);
static_assert(!mpmc::element<const int> && !mpmc::element<volatile int> && !mpmc::element<int&>);

// Blocking calls exist exactly when the wait policy can block.
template <class Q>
concept blocking_push = requires(Q& q) { q.push(1); };
template <class Q>
concept blocking_pop = requires(Q& q) { q.pop(); };
template <class Q>
concept timed_push = requires(Q& q) { q.try_push_for(1, std::chrono::seconds(1)); };
template <class Q>
concept timed_pop = requires(Q& q) { q.try_pop_for(std::chrono::seconds(1)); };
template <class... Ps>
constexpr bool all_blocking = blocking_push<queue<int, Ps...>> && blocking_pop<queue<int, Ps...>> &&
                              timed_push<queue<int, Ps...>> && timed_pop<queue<int, Ps...>>;
template <class... Ps>
constexpr bool no_blocking =
    !blocking_push<queue<int, Ps...>> && !blocking_pop<queue<int, Ps...>> &&
    !timed_push<queue<int, Ps...>> && !timed_pop<queue<int, Ps...>>;
static_assert(all_blocking<> && all_blocking<policy::spin> && all_blocking<policy::park>);
static_assert(no_blocking<policy::no_wait>);
static_assert(queue<int>::can_block && !queue<int, policy::no_wait>::can_block);

// An lvalue is copied or refused, never moved from. Throwing callbacks and constructors are refused.
template <class T, class Arg>
concept can_push = requires(queue<T>& q, Arg&& arg) { q.try_push(std::forward<Arg>(arg)); };
static_assert(can_push<int, const int&> && can_push<std::unique_ptr<int>, std::unique_ptr<int>>);
static_assert(!can_push<std::unique_ptr<int>, std::unique_ptr<int>&>);
static_assert(!can_push<std::unique_ptr<int>, const std::unique_ptr<int>&>);
template <class T, class... Args>
concept can_emplace =
    requires(queue<T>& q, Args&&... args) { q.try_emplace(std::forward<Args>(args)...); };
static_assert(can_emplace<mpmc_test::tracked, int> && !can_emplace<std::string, const char*>);
template <class F>
concept can_consume = requires(queue<int>& q, F f) {
  q.try_consume(f);
  q.try_consume_bulk(f, 1);
};
static_assert(can_consume<decltype([](int&&) noexcept {})>);
static_assert(!can_consume<decltype([](int&&) {})>);

// Every operation is noexcept, on the queue and on its handles.
template <class P, class C>
constexpr bool nothrow = requires(P& p, C& c, int v, std::span<int> s, std::chrono::seconds timeout,
                                  std::chrono::steady_clock::time_point deadline) {
  { p.try_push(v) } noexcept -> std::same_as<status>;
  { p.try_push(std::move(v)) } noexcept -> std::same_as<status>;
  { p.try_emplace(1) } noexcept -> std::same_as<status>;
  { p.try_push_bulk(s) } noexcept -> std::same_as<mpmc::bulk_result>;
  { p.try_push_bulk(&v, 1) } noexcept -> std::same_as<mpmc::bulk_result>;
  { p.push(std::move(v)) } noexcept -> std::same_as<status>;
  { p.try_push_for(1, timeout) } noexcept -> std::same_as<status>;
  { p.try_push_until(1, deadline) } noexcept -> std::same_as<status>;
  { c.try_pop() } noexcept -> std::same_as<mpmc::pop_result<int>>;
  { c.pop() } noexcept -> std::same_as<mpmc::pop_result<int>>;
  { c.try_pop_bulk(&v, 1) } noexcept -> std::same_as<mpmc::bulk_result>;
  {
    c.try_consume([](int&&) noexcept {})
  } noexcept -> std::same_as<status>;
  {
    c.try_consume_bulk([](int&&) noexcept {}, 1)
  } noexcept -> std::same_as<mpmc::bulk_result>;
  { c.try_pop_for(timeout) } noexcept -> std::same_as<mpmc::pop_result<int>>;
  { c.try_pop_until(deadline) } noexcept -> std::same_as<mpmc::pop_result<int>>;
  { p.push_bulk(s) } noexcept -> std::same_as<mpmc::bulk_result>;
  { p.push_bulk(&v, 1) } noexcept -> std::same_as<mpmc::bulk_result>;
  { p.try_push_bulk_for(s, timeout) } noexcept -> std::same_as<mpmc::bulk_result>;
  { p.try_push_bulk_until(s, deadline) } noexcept -> std::same_as<mpmc::bulk_result>;
  { c.pop_bulk(&v, 1) } noexcept -> std::same_as<mpmc::bulk_result>;
  { c.try_pop_bulk_for(&v, 1, timeout) } noexcept -> std::same_as<mpmc::bulk_result>;
  { c.try_pop_bulk_until(&v, 1, deadline) } noexcept -> std::same_as<mpmc::bulk_result>;
};
// The same with a stop token.
template <class P, class C>
constexpr bool stoppable =
    requires(P& p, C& c, int v, std::span<int> s, std::chrono::seconds timeout,
             std::chrono::steady_clock::time_point deadline, std::stop_token stop) {
      { p.push(v, stop) } noexcept -> std::same_as<status>;
      { p.push(1, stop) } noexcept -> std::same_as<status>;
      { p.try_push_for(1, timeout, stop) } noexcept -> std::same_as<status>;
      { p.try_push_until(1, deadline, stop) } noexcept -> std::same_as<status>;
      { p.push_bulk(s, stop) } noexcept -> std::same_as<mpmc::bulk_result>;
      { p.push_bulk(&v, 1, stop) } noexcept -> std::same_as<mpmc::bulk_result>;
      { p.try_push_bulk_for(s, timeout, stop) } noexcept -> std::same_as<mpmc::bulk_result>;
      { c.pop(stop) } noexcept -> std::same_as<mpmc::pop_result<int>>;
      { c.try_pop_for(timeout, stop) } noexcept -> std::same_as<mpmc::pop_result<int>>;
      { c.try_pop_until(deadline, stop) } noexcept -> std::same_as<mpmc::pop_result<int>>;
      { c.pop_bulk(&v, 1, stop) } noexcept -> std::same_as<mpmc::bulk_result>;
      { c.try_pop_bulk_for(&v, 1, timeout, stop) } noexcept -> std::same_as<mpmc::bulk_result>;
    };
static_assert(stoppable<queue<int>, queue<int>>);
// Move-only elements go in bulk through a move iterator: a container of them cannot be copied.
template <class T>
concept pushes_a_container = requires(queue<T>& q, std::vector<T>& v) { q.try_push_bulk(v); };
static_assert(pushes_a_container<int> && !pushes_a_container<std::unique_ptr<int>>);
static_assert(requires(queue<std::unique_ptr<int>>& q, std::unique_ptr<int>* p) {
  q.push_bulk(std::make_move_iterator(p), std::size_t{1});
});

static_assert(nothrow<queue<int>, queue<int>>);
static_assert(nothrow<decltype(std::declval<queue<int>&>().producer()),
                      decltype(std::declval<queue<int>&>().consumer())>);
static_assert(noexcept(std::declval<queue<int>&>().close()));
static_assert(noexcept(std::declval<const queue<int>&>().is_closed()));
static_assert(noexcept(std::declval<const queue<int>&>().size_approx()));
static_assert(noexcept(std::declval<const queue<int>&>().capacity()));

}  // namespace
