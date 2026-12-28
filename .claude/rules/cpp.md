---
paths: ["**/*.{cpp,hpp}"]
---
# C++ rules
Detail: `docs/idea/10-raii-and-lifetime.md`, `docs/idea/11-cpp23-craft.md`, `docs/idea/18-hardening.md`.

- Every header compiles alone, with GCC and Clang, libstdc++ and libc++, and with `-fno-exceptions -fno-rtti`.
- One RAII owner per resource. Rule of zero; otherwise define or delete all five.
- `noexcept` is a promise: a `static_assert` or a concept says why nothing inside can throw.
- No virtual call, `std::function` or allocation on push or pop. A choice is a policy type, not a runtime flag.
- Reject a bad `T` or policy at the call site: a concept, or a `static_assert` whose message starts with `mpmc:`.
- `[[assume]]`, `launder`, `reinterpret_cast`: comment why it is valid.
- Macros only for compiler and platform detection, prefixed `MPMC_`, in `detail/config.hpp`.
- A warning suppression names its reason on the same line.
