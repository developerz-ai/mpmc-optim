# 🛠️ Build and toolchain

**One preset per job, flags stated in the preset, nothing implied by the host.** A build that differs from the preset is a different program; say so next to any number it produced.

As of 2026-11. Tool behaviour below checked on CMake 3.28.3, Ninja 1.11.1, Clang 22.1, GCC 16 (trunk), ccache 4.9.1, x86-64 Linux. Benchmark method: [19-benchmarking.md](19-benchmarking.md). Sanitizer semantics: [16-sanitizers-and-valgrind.md](16-sanitizers-and-valgrind.md). Hardening flags: [18-hardening.md](18-hardening.md).

## Rules

- Core is header-only: an `INTERFACE` target. Flags below build tests and benchmarks; NEVER export them to consumers.
- The library MUST compile with `-fno-exceptions -fno-rtti` and with both libstdc++ and libc++ ([04-api.md](04-api.md)).
- `-ffast-math` is forbidden. Nothing in a queue needs it, and it changes semantics for every consumer TU it leaks into.
- Never `-march=native` in a published result. State a level (`x86-64-v3`) so others can reproduce.
- One sanitizer family per build. ASan+UBSan combine; TSan and MSan do not combine with ASan.
- PGO/BOLT results are reported next to the plain `bench` result, never instead of it.

## Presets

[`CMakePresets.json`](../../CMakePresets.json) is the list, with flags. Shared settings for tests, benchmarks and examples (C++23, warnings, ccache if found): [`cmake/MpmcDev.cmake`](../../cmake/MpmcDev.cmake).

| Preset | Use |
|---|---|
| `dev`, `clang`, `libcxx` | edit, compile, test; `-O0`, library assertions |
| `tidy` | clang-tidy on every compile |
| `asan-ubsan`, `tsan`, `rtsan`, `valgrind` | correctness; `rtsan` needs Clang 20+ ([RealtimeSanitizer](https://clang.llvm.org/docs/RealtimeSanitizer.html)) |
| `coverage` | Clang source coverage |
| `release` | baseline ISA, builds our benchmarks |
| `bench` | `-march=x86-64-v3`, competitors on |

The container of CI's Linux jobs ([`.devcontainer/Dockerfile`](../../.devcontainer/Dockerfile)) has every compiler that `ci.yml` names: `bin/check --ci <job>` runs a job in it, and editors open it as a dev container. Seccomp is off there: ThreadSanitizer needs `personality()`, which Docker's default profile denies. A weekly CI job builds the image and runs one job in it.

Not shipped: `msan` (needs an instrumented libc++), PGO, BOLT, an LTO preset.

Pitfalls:

- CMake appends its own config flags after `CMAKE_CXX_FLAGS`: for `RelWithDebInfo` an `-O1` in the user flags loses to `-O2`. The sanitizer presets set `CMAKE_CXX_FLAGS_RELWITHDEBINFO` for that reason.
- `NDEBUG` MUST NOT change layout ([04-api.md](04-api.md)).
- A child preset that overrides `CMAKE_CXX_FLAGS` replaces the whole string.
- Flags in `CMAKE_CXX_FLAGS` apply to fetched dependencies too. Good for sanitizers, bad for `-Werror`.

## Version

The newest `vX.Y.Z` git tag. [`cmake/MpmcVersion.cmake`](../../cmake/MpmcVersion.cmake) reads it (`git describe`, or the tag `git archive` wrote into `archive-version.txt`; else 0.0.0) and CMake generates `<mpmc/version.hpp>`. `<mpmc/mpmc.hpp>` includes it where it exists, for `#if MPMC_VERSION >= ...`. Only the bare `include/` of a checkout has none: the macro is undefined there.

A commit after a release calls itself by that release: `v0.2.0-17-g...` is 0.2.0. Only the soname does not follow: [27](27-c-abi.md#abi-promise).

## PGO and BOLT pipeline

Not shipped as presets. Recipe, with `bench` flags plus the PGO flag:

```bash
# build 1: -fprofile-generate=build/pgo/raw -fprofile-update=atomic
./<bench> <representative args>                          # writes *.profraw
llvm-profdata merge -o build/pgo/merged.profdata build/pgo/raw
# build 2: -fprofile-use=build/pgo/merged.profdata -Werror=profile-instr-out-of-date
# BOLT: link build 2 with -Wl,--emit-relocs
perf record -e cycles:u -j any,u -o perf.data -- ./<bench> <args>
perf2bolt -p perf.data -o perf.fdata ./<bench>
llvm-bolt ./<bench> -o <bench>.bolt -data=perf.fdata -reorder-blocks=ext-tsp \
          -reorder-functions=cdsort -split-functions -split-all-cold -dyno-stats
```

BOLT commands are from the [BOLT README](https://github.com/llvm/llvm-project/blob/main/bolt/README.md); unrun here.

| Technique | When | When not | How it goes wrong | Check |
|---|---|---|---|---|
| Instrumented PGO | Final benchmark and shipped binaries of *applications* | A header-only library cannot ship a profile; consumers run their own | Counters are racy by default and lose counts under exactly the contention we care about: use `-fprofile-update=atomic` (accepted by Clang 22 and GCC 16). Profile from one workload overfits one matrix cell | `-Werror=profile-instr-out-of-date`; compare against plain `bench` on cells the profile never saw |
| Sample PGO (AutoFDO) | Profile from production-like runs without an instrumented build | No branch-stack support on the CPU ([20-profiling.md](20-profiling.md)) | Stale profile after refactors | Same |
| BOLT | After PGO, for code layout | Tiny hot paths that already fit a few lines: expect little | GCC builds need `-fno-reorder-blocks-and-partition`; needs `--emit-relocs`; needs LBR-style samples or `-instrument` | `-dyno-stats` output, then the benchmark |
| ThinLTO | Default for release | Never for sanitizer builds that are slow enough already | Cache dir grows without bound; prune it (`--thinlto-cache-policy`) | Link time, cache hit on rebuild (checked: cache files written) |
| Full LTO | Only if ThinLTO measurably loses | Day-to-day | Serial link, memory | Measure |

A header-only queue inlines into the caller, so LTO and PGO matter for the *benchmark harness and consumers*, not for a library object. Do not credit the queue with a PGO gain.

## ccache and sccache

ccache is used when found (`MpmcDev.cmake`). For sccache replace the value; do not stack both.

| Setting | Value | Why |
|---|---|---|
| `compiler_check` | `content` in CI, default (`mtime`) locally | CI images restore compilers with fresh mtimes, so every run would miss. Never `none`: a compiler upgrade would return old objects |
| `base_dir` | repo root | Makes absolute paths relative so two checkouts share hits |
| `hash_dir` | keep `true` unless `-fdebug-prefix-map` (or `-ffile-prefix-map`) is used | The CWD lands in debug info. With the prefix map, set `hash_dir = false` to share across directories |
| `sloppiness` | empty by default | Each entry trades correctness for hits. Add only what a counter in `ccache -s` proves you need |
| PCH | `sloppiness = pch_defines,time_macros`, Clang `-fno-pch-timestamp`, GCC `-fpch-preprocess` | Required by the ccache manual, section "Precompiled headers" |
| Clang modules | `sloppiness = modules` | ccache refuses to cache `-fmodules` otherwise |

- Source: `man ccache` 4.9.1 ([online manual](https://ccache.dev/manual/latest.html)).
- Pitfall: PGO. Profile data is an input the cache must see. Check that changing `merged.profdata` causes a miss before trusting cached PGO builds; simplest rule: `CCACHE_DISABLE=1` for PGO and BOLT builds.
- Pitfall: `time_macros` sloppiness with code that really uses `__TIME__` gives stale binaries.
- Pitfall: benchmark builds. A cache hit is the same object, so results do not change, but rebuild the baseline and the candidate with the same compiler binary: the cache key covers it, your memory does not.
- CI: cache the ccache directory keyed on compiler version plus OS image; cap with `max_size`; print `ccache -s` at job end and fail review if the hit rate collapses.
- Check: `ccache -z`, build twice from clean, `ccache -s` shows hits equal to compile count.

## Ninja

| Feature | Use |
|---|---|
| Job pools | `CMAKE_JOB_POOLS=link=2`, `CMAKE_JOB_POOL_LINK=link` (not set by our presets). LTO links are memory-heavy; unbounded parallel links exhaust RAM |
| `ninja -t commands <target>` | Exact command lines |
| `ninja -t inputs`, `-t query`, `-t deps` | Why did this rebuild |
| `ninja -t missingdeps` | Generated-header ordering bugs |
| `ninja -t compdb` | Compilation database without CMake |
| `ninja -t cleandead`, `-t restat`, `-t recompact` | Housekeeping |
| `ninja -d explain` | Reason for each rebuild |
| `.ninja_log` → [ninjatracing](https://github.com/nico/ninjatracing) | Chrome trace of the build; with Clang `-ftime-trace` it embeds per-TU compiler time |
| [ClangBuildAnalyzer](https://github.com/aras-p/ClangBuildAnalyzer) | Aggregates `-ftime-trace`: which headers and template instantiations cost the most |

Subtool list from `ninja -t list` 1.11.1. C++20 named modules need Ninja 1.11+ (dyndep) and CMake 3.28+; the library stays header-based, with a module wrapper as a later option.

## Flags

| Flag | Verdict | Reason |
|---|---|---|
| `-O2` vs `-O3` | Measure both; neither is a default truth | Layout noise can exceed the difference ([19-benchmarking.md](19-benchmarking.md)) |
| `-march=x86-64-v2` / `-v3` / `-v4` | State one. v2 includes CMPXCHG16B and POPCNT, v3 adds AVX2 and BMI, v4 adds AVX-512 | Levels are defined in the [x86-64 psABI](https://gitlab.com/x86-psABIs/x86-64-ABI) |
| `-fno-semantic-interposition`, `-fvisibility=hidden` | On for our binaries | Lets the compiler inline across what would be interposable symbols |
| `-ffunction-sections -fdata-sections` + `--gc-sections`, `--icf=safe` | On for release | Size; `--icf=all` can merge functions whose addresses are compared |
| `-fno-omit-frame-pointer` | On everywhere, including bench | Profiling ([20-profiling.md](20-profiling.md)). State it in reports |
| `-fno-strict-aliasing` | Off (do not add) | It hides aliasing bugs instead of fixing them; the library must be correct under strict aliasing ([10-raii-and-lifetime.md](10-raii-and-lifetime.md)) |
| `-falign-functions=64` | Experiment axis only | A tool for separating layout noise from real effects |
| `-moutline` | Not on x86-64 | Clang 22 prints "'x86_64' does not support '-moutline'; flag ignored" |
| `-fsplit-machine-functions`, `-fbasic-block-address-map` | Clang only | GCC 16 rejects both |
| `-gsplit-dwarf` | Optional for `dev` | Faster links; ccache and distributed builds must carry the `.dwo` |

What NOT to enable: `-ffast-math`, `-march=native` in anything published, `-fno-strict-aliasing`, `-Ofast`, unity builds for tests (they hide missing includes in a header-only library), global `-Werror` for consumers, PCH in the library target, any flag exported through the `INTERFACE` target other than the C++ standard requirement.

## Consumer packaging

| CMake target | What | Package files |
|---|---|---|
| `mpmc::mpmc` | The headers: `INTERFACE`, `cxx_std_23`, `FILE_SET HEADERS`; links `synchronization` on Windows only | `mpmcTargets.cmake` |
| `mpmc::c_static`, `mpmc::c_shared` | The C libraries ([27](27-c-abi.md)) | `mpmcCStaticTargets*.cmake`, `mpmcCSharedTargets*.cmake` |
| `mpmc::c` | The static one, or the shared one where there is no static one | An alias in `mpmcConfig.cmake` |

- One export set per library: a distribution may leave one out, or both, and `find_package(mpmc)` still works. `COMPONENTS c`, `c_static` or `c_shared` fails, with a reason, where the library is missing. Who ships what: [`packaging/`](../../packaging/README.md#distributions).
- Versions: `SameMajorVersion`. `ARCH_INDEPENDENT` when the C libraries are off.
- pkg-config: `mpmc` for the headers, in `share`; `mpmc-c` for C programs, in `lib`, with the system libraries of a static link under `Libs.private` ([`cmake/MpmcInstall.cmake`](../../cmake/MpmcInstall.cmake)).
- An installed tree can be moved: the consumer tests move it before they use it.
- When not top-level, no tests, benchmarks, examples or C libraries are built.
- Also shipped: single-header amalgamation, vcpkg overlay port and Conan recipe ([`packaging/`](../../packaging)).
- Prebuilt C library: `mpmc-c-<platform>.tar.gz` holds the install tree, `LICENSE` and a `README.txt` for people without CMake. The rehearsal and the release run the commands in that file ([`usage.ts`](../../scripts/lib/release/usage.ts)).
- Each CMake and pkg-config route has a consumer test in [`tests/consumer/`](../../tests/consumer), built with `-fno-exceptions -fno-rtti -Werror`.

### The Windows archive

| Decision | Why |
|---|---|
| `mpmc.dll` contains the Visual C++ runtime (`/MT`), unless `CMAKE_MSVC_RUNTIME_LIBRARY` is set | With `/MD` it needs `msvcp140.dll` (`steady_clock`) and `vcruntime140.dll`, and a host in another language may not bring them. Two runtimes in a process are safe while no file, no memory to free and no other runtime object [crosses the boundary](https://learn.microsoft.com/en-us/cpp/c-runtime-library/potential-errors-passing-crt-objects-across-dll-boundaries); none does in `mpmc.h`. The price: a fix in that runtime reaches users with our next release |
| `mpmc_static.lib` is a release build with `/MD` | CMake's default. [Every object in a program](https://learn.microsoft.com/en-us/cpp/build/reference/md-mt-ld-use-run-time-library) has to agree on this option, so a debug or `/MT` program takes the DLL or compiles the amalgamated source |
| The static library needs a linker as new as its compiler (Visual Studio 2026, as of 2026-12) | Microsoft's [rule](https://learn.microsoft.com/en-us/cpp/porting/binary-compat-2015-2017). It says that the import library of a DLL with C exports can work with an older one; not tested here |
| `.tar.gz`, not `.zip` | Windows has `tar` [since Windows 10 build 17063](https://devblogs.microsoft.com/commandline/tar-and-curl-come-to-windows/). One name scheme and one packer, which writes the same bytes for the same tree |
| The Visual Studio generator, not Ninja | Outside a developer prompt Ninja builds with whatever MinGW is in `PATH` |

[`prebuilt.ts`](../../scripts/lib/release/prebuilt.ts) refuses a DLL that imports the runtime: a CI machine has it installed, so no test program would notice.

## Supported compilers and CI

GCC 14 and Clang 20 are the oldest supported; GCC 15 and Clang 22 the newest in CI ([`ci.yml`](../../.github/workflows/ci.yml); tiers: [17](17-testing-and-verification.md#ci-tiers)). MSVC 19.52 is graded too, on x64 ([what runs there](17-testing-and-verification.md#windows)); older ones are untested (As of 2026-12). Clang 19, and Clang 18 with libc++, compile the headers and no CI job runs them (by hand, 2027-01). What cannot work gets one `#error`: [`detail/compiler.hpp`](../../include/mpmc/detail/compiler.hpp).

| Rule | Why |
|---|---|
| libstdc++ and libc++, x86-64 and arm64 | Arm is where missing acquire/release shows ([05-memory-model.md](05-memory-model.md)) |
| Pin toolchains by version; record the compiler in every benchmark report | "Latest" on a hosted runner changes under you |
| Reproducible builds: `-ffile-prefix-map=$PWD=.`, no `__DATE__`/`__TIME__`, `SOURCE_DATE_EPOCH` | |
