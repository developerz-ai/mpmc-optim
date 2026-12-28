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

- `header_only=False` adds the C library as `mpmc::c`, or as `mpmc::c_shared` with `shared=True`. The default package is the same for every compiler and platform.
- `mpmc::mpmc` is the headers in every variant.
- ConanCenter also wants a `recipes/mpmc/config.yml` that lists the version.

## Meson, and everything else

Meson finds an installed copy through pkg-config: `dependency('mpmc')`. There is no wrap: Meson would build the CMake project as the top one, tests included.

## Check a change

With the real tool, on a directory that holds the assets of a release. Everything but vcpkg's own downloads stays in `WORK_DIR`.

```bash
cmake -D ASSETS=<dir> -D SOURCE=<dir>/mpmc-<version>.tar.gz -D VERSION=<version> \
  -D WORK_DIR=build/package -P tests/consumer/package_vcpkg.cmake   # or package_conan.cmake
```
