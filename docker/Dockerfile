# Development and CI image for ufuse.
FROM ubuntu:24.04

ARG LIBFUSE_VERSION=3.18.3
ARG LIBFUSE_SHA256=bcd19582c5e30f7fe45dd86a5540e998590aa01903afc7ebcbeea6c8ac5421ee
ARG UID=1000
ARG GID=1000

ENV DEBIAN_FRONTEND=noninteractive

# The core/universal subset of userver's scripts/docs/en/deps/ubuntu-24.04.md (v3.3);
# database, queue and gRPC drivers are not used.
# Clang 19 rather than the default 18, which cannot use std::expected from GCC 13's libstdc++.
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential ca-certificates ccache clang-19 clang-tools-19 libclang-rt-19-dev llvm-19 clang-format cmake curl gdb git meson ninja-build pkg-config \
    libabsl-dev libbenchmark-dev libboost-context1.83-dev libboost-coroutine1.83-dev libboost-filesystem1.83-dev \
    libboost-iostreams1.83-dev libboost-locale1.83-dev libboost-program-options1.83-dev \
    libboost-stacktrace1.83-dev libboost1.83-dev libbz2-dev libc-ares-dev libcctz-dev libcrypto++-dev \
    libcurl4-openssl-dev libdouble-conversion-dev libev-dev libfmt-dev libgflags-dev libgmock-dev libgtest-dev \
    libidn11-dev libjemalloc-dev liblz4-dev liblzma-dev libnghttp2-dev libpugixml-dev libre2-dev libssl-dev \
    liburing-dev libxxhash-dev libyaml-cpp-dev libzstd-dev netbase unzip zlib1g-dev \
    python3-dev python3-jinja2 python3-pytest python3-venv python3-voluptuous python3-yaml \
    && rm -rf /var/lib/apt/lists/* \
    # Sanitizer reports are unsymbolized, and suppressions cannot match, without it.
    && ln -s /usr/lib/llvm-19/bin/llvm-symbolizer /usr/local/bin/llvm-symbolizer

# Ubuntu 24.04 ships libfuse 3.14; ufuse needs 3.18.
RUN curl -fsSL -o /tmp/fuse.tar.gz \
        "https://github.com/libfuse/libfuse/releases/download/fuse-${LIBFUSE_VERSION}/fuse-${LIBFUSE_VERSION}.tar.gz" \
    && echo "${LIBFUSE_SHA256}  /tmp/fuse.tar.gz" | sha256sum -c - \
    && tar -xzf /tmp/fuse.tar.gz -C /tmp \
    && meson setup /tmp/fuse-build "/tmp/fuse-${LIBFUSE_VERSION}" --prefix=/usr --buildtype=release -Dtests=false \
    && ninja -C /tmp/fuse-build install \
    # Reference filesystems for latency comparisons and environment checks.
    && install -m 0755 /tmp/fuse-build/example/hello_ll /tmp/fuse-build/example/passthrough_ll /usr/local/bin/ \
    && ldconfig \
    && rm -rf /tmp/fuse*

# An unprivileged user matching the host, so files in the bind mount keep their owner.
RUN userdel --remove ubuntu \
    && groupadd --gid "${GID}" dev \
    && useradd --create-home --uid "${UID}" --gid "${GID}" --shell /bin/bash dev \
    # Pre-created so that the named volumes inherit this ownership.
    && install -d -o dev -g dev /home/dev/build /home/dev/.cache /home/dev/.cache/cpm /home/dev/.cache/ccache

# userver's coroutine stack usage monitor needs userfaultfd, which unprivileged containers may not use;
# debug builds assert on the failure.
ENV USERVER_ENABLE_STACK_USAGE_MONITOR=0

ENV UFUSE_BUILD_ROOT=/home/dev/build \
    CPM_SOURCE_CACHE=/home/dev/.cache/cpm \
    CCACHE_DIR=/home/dev/.cache/ccache

USER dev
WORKDIR /workspace
