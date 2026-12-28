// expect: mpmc: the allocator must use raw pointers
#include <mpmc/queue.hpp>

#include <cstddef>
#include <memory>
#include <type_traits>

template <class T>
struct offset_ptr {  // stands for a pointer into shared memory
  T* p;
};

template <class T>
struct fancy {
  using value_type = T;
  using pointer = std::conditional_t<MPMC_CONTROL, T*, offset_ptr<T>>;

  fancy() = default;
  template <class U>
  fancy(const fancy<U>&) noexcept {}
  pointer allocate(std::size_t n) { return {std::allocator<T>().allocate(n)}; }
  void deallocate(pointer, std::size_t) noexcept {}
  bool operator==(const fancy&) const = default;
};
mpmc::queue<int, mpmc::policy::allocator<fancy<std::byte>>> q(8);
