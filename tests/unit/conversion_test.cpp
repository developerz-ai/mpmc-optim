// What a push does with an argument that is not a T, who may call an operation, and what
// `checked` sees inside a slot window. The conversion does not depend on the ring: one queue type
// per element stands for all.
#include <mpmc/queue.hpp>

#include <chrono>
#include <memory>
#include <string>
#include <utility>

#include "death.hpp"
#include "support/check.hpp"

using mpmc::status;
using namespace std::chrono_literals;
using namespace mpmc_test;
namespace policy = mpmc::policy;

namespace {

struct base {
  virtual ~base() = default;
};
struct derived : base {};
using base_queue = mpmc::queue<std::shared_ptr<base>>;
using derived_job = std::shared_ptr<derived>;

struct point {
  int x;
  int y;
};

struct source {};
struct from_explicit {
  explicit from_explicit(source) noexcept {}
};
struct from_throwing {
  from_throwing(source) {}  // NOLINT: implicit on purpose
};

template <class Q, class Arg>
concept can_push = requires(Q& q, Arg&& arg) { q.try_push(std::forward<Arg>(arg)); };
template <class Q, class Arg>
concept can_wait_push = requires(Q& q, Arg&& arg) {
  q.push(std::forward<Arg>(arg));
  q.try_push_for(std::forward<Arg>(arg), 1s);
  q.try_push_until(std::forward<Arg>(arg), std::chrono::steady_clock::now());
};

// A conversion that needs `explicit` stays with try_emplace.
static_assert(!can_push<mpmc::queue<from_explicit>, source>);
// An rvalue whose conversion may throw is refused, not converted early and lost on `full`.
static_assert(!can_push<mpmc::queue<from_throwing>, source>);
static_assert(!can_wait_push<mpmc::queue<from_throwing>, source>);
static_assert(can_push<mpmc::queue<from_throwing>, from_throwing>);
// Nothing can be moved out of a literal or an lvalue of another type: those convert at the call.
static_assert(can_push<mpmc::queue<std::string>, const char (&)[4]>);
static_assert(can_push<mpmc::queue<std::string>, const char*&>);
static_assert(can_push<mpmc::queue<int>, double> && can_push<mpmc::queue<double>, int&>);
static_assert(can_push<base_queue, std::shared_ptr<derived>> &&
              can_wait_push<base_queue, std::shared_ptr<derived>>);
static_assert(can_push<base_queue, std::shared_ptr<derived>&>);
static_assert(can_push<base_queue, std::nullptr_t>);

// A const queue or handle offers the observers and nothing else.
template <class Q>
concept writes =
    requires(Q& q) { q.try_push(1); } || requires(Q& q) { q.try_emplace(1); } ||
    requires(Q& q, int v) { q.try_push_bulk(&v, 1); } || requires(Q& q) { q.push(1); } ||
    requires(Q& q) { q.try_pop(); } || requires(Q& q) { q.pop(); } ||
    requires(Q& q) { q.try_pop_for(1s); } || requires(Q& q, int v) { q.try_pop_bulk(&v, 1); } ||
    requires(Q& q) { q.try_consume([](int&&) noexcept {}); } || requires(Q& q) { q.close(); };
template <class Q>
concept observes = requires(Q& q) {
  q.is_closed();
  q.capacity();
  q.size_approx();
};
using int_queue = mpmc::queue<int>;
static_assert(writes<int_queue> && observes<int_queue> && observes<const int_queue>);
static_assert(!writes<const int_queue>);
static_assert(!writes<const int_queue::producer_handle> &&
              !writes<const int_queue::consumer_handle>);
static_assert(observes<const int_queue::producer_handle>);

// Every push form, refused once: the argument must come back whole.
template <class Push>
void keeps_the_argument(status why, Push push) {
  base_queue q(1);
  MPMC_CHECK_EQ(q.try_emplace(std::make_shared<base>()), status::ok);
  if (why == status::closed) q.close();
  auto job = std::make_shared<derived>();
  const derived* const address = job.get();
  MPMC_CHECK_EQ(push(q, std::move(job)), why);
  MPMC_CHECK(job.get() == address);
  MPMC_CHECK_EQ(job.use_count(), 1);
}

}  // namespace

TEST("a refused push leaves an argument of a convertible type untouched") {
  for (const status why : {status::full, status::closed}) {
    keeps_the_argument(why,
                       [](base_queue& q, derived_job&& job) { return q.try_push(std::move(job)); });
    keeps_the_argument(
        why, [](base_queue& q, derived_job&& job) { return q.try_push_for(std::move(job), 1ms); });
    keeps_the_argument(why, [](base_queue& q, derived_job&& job) {
      return q.try_push_until(std::move(job), std::chrono::steady_clock::now() + 1ms);
    });
    keeps_the_argument(why, [](base_queue& q, derived_job&& job) {
      return q.producer().try_push(std::move(job));
    });
  }
  keeps_the_argument(status::closed,
                     [](base_queue& q, derived_job&& job) { return q.push(std::move(job)); });
}

TEST("a retried push of a convertible type delivers the object") {
  base_queue q(1);
  MPMC_CHECK_EQ(q.try_emplace(std::make_shared<base>()), status::ok);
  auto job = std::make_shared<derived>();
  const base* const address = job.get();
  int refused = 0;
  while (q.try_push(std::move(job)) != status::ok) {
    ++refused;
    MPMC_CHECK(q.try_pop().has_value());
  }
  MPMC_CHECK_EQ(refused, 1);
  MPMC_CHECK(job == nullptr);  // moved from exactly when the push succeeded
  MPMC_CHECK(q.try_pop().value().get() == address);
}

namespace {

struct header {
  unsigned length : 12;
  unsigned kind : 4;
};
struct [[gnu::packed]] wire {
  char tag;
  unsigned length;
};
// Constructible from anything, as std::any is: a copy must still pick the copy constructor.
struct greedy {
  greedy() = default;
  greedy(const greedy&) noexcept = default;
  greedy(greedy&&) noexcept = default;
  template <class U>
  greedy(U&&) {}  // NOLINT: implicit and throwing on purpose
};
static_assert(can_push<mpmc::queue<greedy>, greedy&> &&
              can_wait_push<mpmc::queue<greedy>, greedy&>);
static_assert(can_push<mpmc::queue<greedy>, const greedy&>);
static_assert(!can_push<mpmc::queue<std::unique_ptr<int>>, std::unique_ptr<int>&>);
static_assert(!can_wait_push<mpmc::queue<std::unique_ptr<int>>, const std::unique_ptr<int>&>);

}  // namespace

TEST("an lvalue is copied through const T&: bit-fields, packed members, greedy constructors") {
  mpmc::queue<unsigned> numbers(8);
  header h{7, 1};
  const wire w{'x', 9};
  MPMC_CHECK_EQ(numbers.try_push(h.length), status::ok);
  MPMC_CHECK_EQ(numbers.push(w.length), status::ok);
  MPMC_CHECK_EQ(numbers.try_push_for(h.kind, 1ms), status::ok);
  MPMC_CHECK_EQ(numbers.try_push_until(w.length, std::chrono::steady_clock::now()), status::ok);
  MPMC_CHECK_EQ(numbers.producer().try_push(h.length), status::ok);
  for (const unsigned expected : {7u, 9u, 1u, 9u, 7u}) {
    MPMC_CHECK_EQ(numbers.try_pop().value(), expected);
  }

  mpmc::queue<greedy> anything(4);
  greedy value;
  const greedy constant;
  MPMC_CHECK_EQ(anything.try_push(value), status::ok);
  MPMC_CHECK_EQ(anything.push(constant), status::ok);
  MPMC_CHECK_EQ(anything.try_push_for(value, 1ms), status::ok);
  MPMC_CHECK_EQ(anything.try_push(greedy()), status::ok);
}

TEST("a push takes braces, literals and lvalues of other types") {
  mpmc::queue<point> points(2);
  MPMC_CHECK_EQ(points.try_push({1, 2}), status::ok);
  MPMC_CHECK_EQ(points.push({3, 4}), status::ok);
  MPMC_CHECK_EQ(points.try_pop().value().y, 2);
  MPMC_CHECK_EQ(points.try_pop().value().x, 3);

  mpmc::queue<const char*> pointers(2);
  MPMC_CHECK_EQ(pointers.try_push(nullptr), status::ok);
  MPMC_CHECK_EQ(pointers.try_push(0), status::ok);
  MPMC_CHECK(pointers.try_pop().value() == nullptr && pointers.try_pop().value() == nullptr);

  mpmc::queue<std::string> words(2);
  const char* word = "lvalue";
  MPMC_CHECK_EQ(words.try_push("literal"), status::ok);
  MPMC_CHECK_EQ(words.try_push(word), status::ok);
  MPMC_CHECK_EQ(words.try_pop().value(), "literal");
  MPMC_CHECK_EQ(words.try_pop().value(), "lvalue");

  mpmc::queue<long> numbers(1);
  const int small = 7;
  MPMC_CHECK_EQ(numbers.try_push(small), status::ok);
  MPMC_CHECK_EQ(numbers.try_pop().value(), 7L);
}

namespace {

using checked_queue = mpmc::queue<int, policy::checked>;

// An element that acts when it dies. In try_consume that is inside the slot window.
struct last_word {
  using action = void (*)() noexcept;
  action act;
  explicit last_word(action a) noexcept : act(a) {}
  last_word(last_word&& o) noexcept : act(std::exchange(o.act, nullptr)) {}
  ~last_word() {
    if (act != nullptr) act();
  }
};
using mail_queue = mpmc::queue<last_word, policy::checked>;

// Iterators that use a queue while a bulk call runs through them.
struct reading_input {
  using value_type = int;
  using difference_type = std::ptrdiff_t;
  checked_queue* q;
  int operator*() const noexcept { return q->try_pop().value_or(0); }
  reading_input& operator++() noexcept { return *this; }
  void operator++(int) noexcept {}
};
struct pushing_output {
  using difference_type = std::ptrdiff_t;
  checked_queue* q;
  pushing_output& operator*() noexcept { return *this; }
  pushing_output& operator=(int v) noexcept {
    static_cast<void>(q->try_push(int{v}));
    return *this;
  }
  pushing_output& operator++() noexcept { return *this; }
  pushing_output operator++(int) noexcept { return *this; }
};

}  // namespace

TEST("checked: destructors and iterators inside a slot window must not re-enter the queue") {
  MPMC_CHECK(aborts_with("mpmc", [] {
    static mail_queue mail(4);
    static_cast<void>(
        mail.try_emplace([]() noexcept { static_cast<void>(mail.try_emplace(nullptr)); }));
    static_cast<void>(mail.try_consume([](last_word&&) noexcept {}));  // destroyed in its slot
  }));
  MPMC_CHECK(aborts_with("mpmc", [] {
    static checked_queue q(4);
    static_cast<void>(q.try_push(1));
    static_cast<void>(q.try_push_bulk(reading_input{&q}, 1));
  }));
  MPMC_CHECK(aborts_with("mpmc", [] {
    static checked_queue q(4);
    static_cast<void>(q.try_push(1));
    static_cast<void>(q.try_pop_bulk(pushing_output{&q}, 1));
  }));
  MPMC_CHECK(exits_cleanly([] {
    static mail_queue mail(4);
    static_cast<void>(
        mail.try_emplace([]() noexcept { static_cast<void>(mail.try_emplace(nullptr)); }));
    MPMC_CHECK(mail.try_pop().has_value());  // moved out first: it dies after the pop has returned
  }));
}
