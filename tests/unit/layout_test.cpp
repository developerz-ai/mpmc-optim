// ABI pins: users put queue<T> in their own interfaces, so its size is ours to keep. A change here
// needs a new inline namespace (docs/idea/04-api.md). This file passes by compiling.
#include <mpmc/queue.hpp>

#include <cstddef>

namespace {

namespace policy = mpmc::policy;
using mpmc::queue;

// Other targets have other spacing or pointers, and no released layout to protect yet.
constexpr bool pinned_target = mpmc::destructive_size == 128 && sizeof(void*) == 8;

template <class T, std::size_t Size, std::size_t Align>
struct pin {
  static_assert(!pinned_target || sizeof(T) == Size);
  static_assert(!pinned_target || alignof(T) == Align);
};

struct record {
  std::byte bytes[100];
};

template struct pin<queue<int>, 640, 128>;
template struct pin<queue<record>, 640, 128>;
template struct pin<queue<int, policy::no_wait>, 384, 128>;
template struct pin<queue<int, policy::spin>, 384, 128>;
template struct pin<queue<int, policy::interleaved>, 640, 128>;
template struct pin<queue<int, policy::padded>, 640, 128>;
template struct pin<queue<int, policy::counters>, 640, 128>;
template struct pin<queue<int, policy::checked>, 768, 128>;
template struct pin<queue<int, policy::single_producer>, 640, 128>;
template struct pin<queue<int, policy::single_producer, policy::single_consumer>, 640, 128>;

// Inline slots: 16 bytes for an int, 112 for a record, 128 when padded, bare elements in an SPSC
// ring.
template <class T, class... Ps>
using inline_queue = queue<T, policy::no_wait, policy::static_capacity<64>, Ps...>;
template struct pin<inline_queue<int>, 256 + 64 * 16, 128>;
template struct pin<inline_queue<int, policy::interleaved>, 256 + 64 * 16, 128>;
template struct pin<inline_queue<record>, 256 + 64 * 112, 128>;
template struct pin<inline_queue<int, policy::padded>, 256 + 64 * 128, 128>;
template struct pin<inline_queue<int, policy::single_producer, policy::single_consumer>,
                    256 + 64 * 4, 128>;

template struct pin<queue<int>::producer_handle, 8, 8>;
template struct pin<queue<int>::consumer_handle, 8, 8>;
template struct pin<queue<int, policy::counters>::producer_handle, 48, 8>;

}  // namespace
