#include "../driver/subject.hpp"
#include "mpmc_queue.hpp"

namespace bench {
namespace {

namespace policy = mpmc::policy;

template <class T, wait_mode W>
using by_default = mpmc_queue<T, waiting_t<W>>;
#if defined(MPMC_ABI_TAG)
using interleaved_layout = policy::interleaved;
#else  // --baseline with a release before v1.0.0
using interleaved_layout = policy::compact;
#endif
template <class T, wait_mode W>
using interleaved = mpmc_queue<T, waiting_t<W>, interleaved_layout>;
template <class T, wait_mode W>
using padded = mpmc_queue<T, waiting_t<W>, policy::padded>;
template <class T, wait_mode W>
using parking = mpmc_queue<T, policy::spin_then_park>;
template <class T, wait_mode W>
using sleeping = mpmc_queue<T, policy::park>;
template <class T, wait_mode W>
using mpsc = mpmc_queue<T, waiting_t<W>, policy::single_consumer>;
template <class T, wait_mode W>
using spmc = mpmc_queue<T, waiting_t<W>, policy::single_producer>;
template <class T, wait_mode W>
using spsc = mpmc_queue<T, waiting_t<W>, policy::single_producer, policy::single_consumer>;

constexpr subject ours(std::string_view name, std::string_view settings) {
  return {.name = name,
          .source = "include/mpmc",
          .contract = "bounded, FIFO by ticket, a stalled thread blocks its slot",
          .settings = settings,
          .native_batch = true,
          .takes_allocator = true};
}
constexpr subject with_roles(subject s, bool single_producer, bool single_consumer) {
  s.single_producer = single_producer;
  s.single_consumer = single_consumer;
  return s;
}

constexpr auto poll = wait_mode::poll;
constexpr auto spin = wait_mode::spin;
constexpr auto block = wait_mode::block;

constexpr subject family[] = {
    describe<by_default, poll, spin, block>(
        ours("mpmc",
             "default layout (contiguous; interleaved up to v0.2.0); no_wait for poll, spin for "
             "spin, spin_then_park for block")),
    describe<interleaved, poll, spin, block>(
        ours("mpmc-interleaved", "as mpmc, with the interleaved layout")),
    describe<padded, poll>(ours("mpmc-padded", "no_wait, padded layout")),
    describe<parking, poll>(ours("mpmc-default", "queue<T>: try_* on a queue that can park")),
    describe<sleeping, block>(ours("mpmc-park", "park: sleeps at once")),
    describe<mpsc, poll>(with_roles(ours("mpmc-mpsc", "no_wait, single_consumer"), false, true)),
    describe<spmc, poll>(with_roles(ours("mpmc-spmc", "no_wait, single_producer"), true, false)),
    describe<spsc, poll, spin>(
        with_roles(ours("mpmc-spsc", "single_producer and single_consumer"), true, true)),
};

}  // namespace

std::span<const subject> subjects() noexcept { return family; }

}  // namespace bench
