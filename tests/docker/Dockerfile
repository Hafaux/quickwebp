# The tools for the Linux jobs of tests/all.sh.
FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
    clang lld llvm libclang-rt-19-dev gcc g++ cmake ninja-build git ca-certificates \
    libpng-dev zlib1g-dev libsimde-dev pkg-config python3 \
  && rm -rf /var/lib/apt/lists/*
ENV CMAKE_GENERATOR=Ninja
