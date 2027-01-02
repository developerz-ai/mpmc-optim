// expect: push\(T\(...\)\)
#include <mpmc/queue.hpp>

// As std::function is from a lambda: the capture may need memory.
struct job {
  job(job&&) noexcept = default;
  template <class F>
  job(F) noexcept(MPMC_CONTROL) {}  // NOLINT(google-explicit-constructor)
};
mpmc::status give(mpmc::queue<job>& q) {
  return q.push([] {});
}
