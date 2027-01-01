# 📦 Packaging

Files for package managers. They are templates: a release replaces the names between `@` signs and publishes each folder as an asset. Nothing here is edited for a release. To install the library, follow the [main README](../README.md#-install).

| Folder | Release asset | Goes upstream to |
|---|---|---|
| [vcpkg](vcpkg/mpmc) | `mpmc-vcpkg.tar.gz` | `ports/mpmc` in microsoft/vcpkg |
| [conan](conan) | `mpmc-conan.tar.gz` | `recipes/mpmc/all` in conan-io/conan-center-index |

| Name | Becomes |
|---|---|
| `MPMC_VERSION` | The tag without its `v` |
| `MPMC_SOURCE_URL` | Address of `mpmc-<version>.tar.gz` in that release |
| `MPMC_SOURCE_SHA256`, `MPMC_SOURCE_SHA512` | Its hashes |

`stamp()` in [`scripts/lib/release/files.ts`](../scripts/lib/release/files.ts) does the replacing and fails on a name it does not know.

## vcpkg

```bash
vcpkg install mpmc --overlay-ports=mpmc-vcpkg         # from the unpacked asset
vcpkg install 'mpmc[c]' --overlay-ports=mpmc-vcpkg    # adds the C libraries
vcpkg install mpmc --head --overlay-ports=packaging/vcpkg   # newest main, from a checkout
```

- In a project with a `vcpkg.json`: list `mpmc` under `dependencies` and the folder under `overlay-ports` in `vcpkg-configuration.json`.
- Without `--head` the port in a checkout stops at `Invalid SHA512`: only a stamped port knows a release.
- `version-string` is what lets vcpkg read the unstamped port. Going upstream, rename the key to `version`: `vcpkg x-add-version mpmc` refuses the other one.

## Conan 2

```bash
conan create mpmc-conan --build=missing --settings=compiler.cppstd=23
conan create mpmc-conan --build=missing --settings=compiler.cppstd=23 --options='mpmc/*:header_only=False'
```

- `header_only=False` adds the C library as `mpmc::c_static`, or as `mpmc::c_shared` with `shared=True`; `mpmc::c` is the one that is there. The default package is the same for every compiler and platform.
- `mpmc::mpmc` is the headers in every variant.
- ConanCenter also wants a `recipes/mpmc/config.yml` that lists the version.

## Meson, and everything else

Meson finds an installed copy through pkg-config: `dependency('mpmc')` for the C++ headers, `dependency('mpmc-c')` for the C library. There is no wrap: Meson would build the CMake project as the top one, tests included.

## Distributions

Build once with `-DMPMC_BUILD_C_API=ON -DMPMC_BUILD_TESTS=OFF -DMPMC_BUILD_EXAMPLES=OFF`, then split or leave out as your policy says. `find_package(mpmc)` works with what is there; `COMPONENTS c`, `c_static` or `c_shared` fails where the library is missing.

| Package | Files |
|---|---|
| Runtime | `libmpmc.so.1`, `libmpmc.so.<version>` |
| Development | `include/mpmc`, `mpmcConfig*.cmake`, `mpmcTargets.cmake`, `mpmc.pc`, `mpmc-c.pc`, `libmpmc.so`, `mpmcCSharedTargets*.cmake` |
| Static library, or none | `libmpmc.a`, `mpmcCStaticTargets*.cmake` |

A library and its `Targets*.cmake` files go together: CMake refuses the package when it finds only the second.

## Check a change

With the real tool, on a directory that holds the assets of a release. Everything but vcpkg's own downloads stays in `WORK_DIR`.

```bash
cmake -D ASSETS=<dir> -D SOURCE=<dir>/mpmc-<version>.tar.gz -D VERSION=<version> \
  -D WORK_DIR=build/package -P tests/consumer/package_vcpkg.cmake   # or package_conan.cmake
```
