#!/bin/sh
# musl and, in a linux/386 container, 32 bits. Inside a fresh Alpine, with the checkout at /src:
#   docker run --rm --platform linux/386 --volume "$PWD:/src:ro" alpine:3.25 sh /src/tests/ports/alpine.sh
set -eu
build=/tmp/build

apk add --quiet g++ cmake samurai python3
cmake -S /src -B "$build" -G Ninja -D CMAKE_BUILD_TYPE=Release -D CMAKE_CXX_FLAGS_RELEASE=-O1 \
  -D CMAKE_COMPILE_WARNING_AS_ERROR=ON
# First as a user has it: g++ on musl comes without the kernel's headers.
cmake --build "$build" --target mpmc_header_check mpmc_c mpmc_c_shared
# One test of the 32-bit futex needs them.
apk add --quiet linux-headers
cmake -S /src -B "$build" -U MPMC_HAS_SECCOMP
cmake --build "$build"

ctest --test-dir "$build" --parallel "$(nproc)" --output-on-failure --no-tests=error \
  --label-exclude '^(compile-fail|consumer)$'
# Of the consumer tests, those that look at the C library and compile nothing.
ctest --test-dir "$build" --output-on-failure --no-tests=error \
  --tests-regex '^c_api_(symbols|two_versions_test|python)$'
