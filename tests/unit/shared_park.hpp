// Two shared libraries with hidden visibility, each with its own copy of every inline function of
// the headers, and one queue between them: shared_park_test.cpp.
#pragma once

#include <mpmc/queue.hpp>

namespace shared_park {

using queue = mpmc::queue<int, mpmc::policy::park>;

// shared_park_sleeper.cpp. Sleep in that library until the queue lets them through.
[[gnu::visibility("default")]] mpmc::pop_result<int> pops(queue& q);
[[gnu::visibility("default")]] mpmc::status pushes(queue& q, int value);

// shared_park_waker.cpp. Neither waits.
[[gnu::visibility("default")]] mpmc::status sends(queue& q, int value);
[[gnu::visibility("default")]] mpmc::pop_result<int> takes(queue& q);
[[gnu::visibility("default")]] void closes(queue& q);

}  // namespace shared_park
