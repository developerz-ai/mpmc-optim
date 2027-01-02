# The Linux runner of ci.yml as this repository sees it: the same Ubuntu, and so the same compiler
# packages. `bin/check --ci <job>` and the dev container use it. Names and versions that ci.yml has too
# are compared by scripts/lib/ci/container.test.ts.
FROM ubuntu:26.04 AS ci
ARG TARGETARCH
ENV DEBIAN_FRONTEND=noninteractive LANG=C.UTF-8
# rustc, python3 and jq: tests run them. clangd: the editor of the dev container.
RUN apt-get update -qq \
  && apt-get install -y -qq --no-install-recommends \
    g++ g++-14 g++-15 \
    clang-20 libclang-rt-20-dev \
    clang-22 libclang-rt-22-dev libc++-22-dev libc++abi-22-dev \
    clang-format-22 clang-tidy-22 clangd-22 llvm-22 \
    cmake ninja-build ccache pkg-config git valgrind shellcheck \
    rustc python3 jq ca-certificates curl unzip xz-utils \
  && rm -rf /var/lib/apt/lists/*

COPY .bun-version /tmp/bun-version
RUN case $TARGETARCH in arm64) arch=aarch64 ;; *) arch=x64 ;; esac \
  && cd /tmp \
  && curl -fsSLo bun.zip "https://github.com/oven-sh/bun/releases/download/bun-v$(cat bun-version)/bun-linux-$arch.zip" \
  && unzip -q bun.zip && install "bun-linux-$arch/bun" /usr/local/bin/ \
  && ln -s bun /usr/local/bin/bunx \
  && rm -rf bun*

# The version and the amd64 sum are those of ci.yml.
ENV ACTIONLINT=1.7.12
RUN case $TARGETARCH in \
    arm64) sum=325e971b6ba9bfa504672e29be93c24981eeb1c07576d730e9f7c8805afff0c6 ;; \
    *) sum=8aca8db96f1b94770f1b0d72b6dddcb1ebb8123cb3712530b08cc387b349a3d8 ;; \
  esac \
  && cd /tmp \
  && curl -fsSLo actionlint.tgz "https://github.com/rhysd/actionlint/releases/download/v$ACTIONLINT/actionlint_${ACTIONLINT}_linux_${TARGETARCH:-amd64}.tar.gz" \
  && echo "$sum  actionlint.tgz" | sha256sum --check \
  && tar -xzf actionlint.tgz -C /usr/local/bin actionlint \
  && rm actionlint.tgz

# bin/check --ci runs in place where this is set.
ENV MPMC_CONTAINER=ci MPMC_CXX="clang++-22 g++-15"

# What the packages stage needs on top: Conan builds with make. The runners have the newest vcpkg too.
FROM ci AS packages
ENV PIPX_HOME=/opt/pipx PIPX_BIN_DIR=/usr/local/bin VCPKG_FORCE_SYSTEM_BINARIES=1
RUN apt-get update -qq \
  && apt-get install -y -qq --no-install-recommends pipx make zip \
  && rm -rf /var/lib/apt/lists/* \
  && pipx install conan==2.35.0 \
  && git clone -q --depth 1 https://github.com/microsoft/vcpkg /opt/vcpkg \
  && /opt/vcpkg/bootstrap-vcpkg.sh -disableMetrics \
  && ln -s /opt/vcpkg/vcpkg /usr/local/bin/ \
  && mkdir -p /opt/vcpkg/downloads \
  && chmod a+rwX /opt/vcpkg /opt/vcpkg/downloads
