// Stackful coroutines: a modelled thread runs the shipped code unchanged and stops at each atomic
// step. A switch is a few instructions; ucontext would add a system call to each.
#pragma once

#include <cstddef>
#include <memory>

#include "thread_locals.hpp"

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define MC_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(MC_ASAN)
#define MC_ASAN_FIBERS 1
#include <sanitizer/asan_interface.h>
#include <sanitizer/common_interface_defs.h>
#endif

#if !(defined(__x86_64__) || defined(__aarch64__)) || defined(_WIN32)
#error "model checker: no context switch for this target"
#endif

namespace mc::detail {

// Saves the caller's context to *from and continues the one at `to`. Every callee-saved register is
// in the clobber list, so the compiler spills what is live; only sp, fp and pc are switched by hand.
// Branches with a jump, not a return: a shadow stack would reject the return.
[[gnu::noinline]] inline void switch_stack(void** from, void* to) noexcept {
#if defined(__x86_64__)
  __asm__ __volatile__(
      "leaq -128(%%rsp), %%rsp\n\t"  // the red zone belongs to this frame
      "pushq %%rbp\n\t"
      "leaq 1f(%%rip), %%rax\n\t"
      "pushq %%rax\n\t"
      "movq %%rsp, (%%rdi)\n\t"
      "movq %%rsi, %%rsp\n\t"
      "popq %%rax\n\t"
      "jmp *%%rax\n"
      "1:\n\t"
      "popq %%rbp\n\t"
      "leaq 128(%%rsp), %%rsp\n\t"
      : "+D"(from), "+S"(to)
      :
      : "rax", "rbx", "rcx", "rdx", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15", "xmm0",
        "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11",
        "xmm12", "xmm13", "xmm14", "xmm15", "memory", "cc");
#else
  register void** x0 __asm__("x0") = from;
  register void* x1 __asm__("x1") = to;
  __asm__ __volatile__(
      "adr x16, 1f\n\t"
      "stp x29, x16, [sp, #-16]!\n\t"
      "mov x17, sp\n\t"
      "str x17, [x0]\n\t"
      "mov sp, x1\n\t"
      "ldp x29, x16, [sp], #16\n\t"
      "br x16\n"
      "1:\n\t"
      "hint #36\n\t"  // bti j
      : "+r"(x0), "+r"(x1)
      :
      : "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14", "x15",
        "x16", "x17", "x19", "x20", "x21", "x22", "x23", "x24", "x25", "x26", "x27", "x28", "x30",
        "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", "v10", "v11", "v12", "v13",
        "v14", "v15", "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25", "v26",
        "v27", "v28", "v29", "v30", "v31", "memory", "cc");
#endif
}

// A stack and where it stopped. Restarting abandons whatever ran on it: nothing is unwound, so
// what runs here must own no memory outside the run's arena.
class fiber {
 public:
#if defined(MC_ASAN_FIBERS)
  static constexpr std::size_t stack_size = std::size_t{256} * 1024;
#else
  static constexpr std::size_t stack_size = std::size_t{64} * 1024;
#endif

  fiber() = default;  // the thread that resumes the others: it already has a stack
  explicit fiber(void (*entry)()) : stack_(new std::byte[stack_size]), entry_(entry) {}

  void restart() noexcept {
#if defined(MC_ASAN_FIBERS)
    __asan_unpoison_memory_region(stack_.get(), stack_size);
    asan_bottom_ = stack_.get();
    asan_size_ = stack_size;
#endif
    // Both targets want sp aligned to 16.
    static_assert(__STDCPP_DEFAULT_NEW_ALIGNMENT__ >= 16 && stack_size % 16 == 0);
    void** const sp = reinterpret_cast<void**>(stack_.get() + stack_size) - 2;
#if defined(__x86_64__)
    sp[0] = reinterpret_cast<void*>(entry_);  // popped: leaves sp as after a call
    sp[1] = nullptr;                          // the return address: entry never returns
#else
    sp[0] = nullptr;  // fp
    sp[1] = reinterpret_cast<void*>(entry_);
#endif
    sp_ = static_cast<void*>(sp);
    locals_ = {};  // the run before may have been abandoned inside an operation
  }

  // Stops the running fiber `self` and continues this one.
  void resume_from(fiber& self) noexcept {
    self.locals_.leave();
    locals_.enter();
#if defined(MC_ASAN_FIBERS)
    __sanitizer_start_switch_fiber(&self.asan_fake_, asan_bottom_, asan_size_);
    previous = &self;
#endif
    switch_stack(&self.sp_, sp_);
    self.arrived();
  }
  // First thing on a restarted stack, and after every switch back.
  void arrived() noexcept {
#if defined(MC_ASAN_FIBERS)
    const void* bottom = nullptr;
    std::size_t size = 0;
    __sanitizer_finish_switch_fiber(asan_fake_, &bottom, &size);
    previous->asan_bottom_ = bottom;
    previous->asan_size_ = size;
#endif
  }

 private:
  std::unique_ptr<std::byte[]> stack_;
  void (*entry_)() = nullptr;
  void* sp_ = nullptr;
  thread_locals locals_;
#if defined(MC_ASAN_FIBERS)
  static inline fiber* previous = nullptr;
  void* asan_fake_ = nullptr;
  const void* asan_bottom_ = nullptr;
  std::size_t asan_size_ = 0;
#endif
};

}  // namespace mc::detail
