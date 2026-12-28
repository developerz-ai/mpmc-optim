#include "../driver/subject.hpp"
#include "mutex_queue.hpp"

namespace bench {

constexpr subject family[] = {
    describe<mutex_queue, wait_mode::poll, wait_mode::block>({
        .name = "mutex-deque",
        .source = "bench/subjects/mutex_queue.hpp",
        .contract = "bounded, FIFO, blocking",
        .settings = "std::mutex and std::deque; two condition variables, only for block",
    }),
};

std::span<const subject> subjects() noexcept { return family; }

}  // namespace bench
