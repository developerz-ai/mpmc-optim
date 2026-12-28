// Counts every call of the global operator new in this executable. The definitions replace the
// library's, so a test that includes this is not built under TSan, whose runtime defines the same
// operators.
#pragma once

#include <cstddef>

namespace memory_test {

struct new_calls {
  std::size_t count;
  std::size_t bytes;  // of the latest call
};
[[nodiscard]] new_calls calls_of_new() noexcept;

}  // namespace memory_test
