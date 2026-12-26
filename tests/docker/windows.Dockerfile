# The tools for the windows job of tests/all.sh: MinGW builds the tests, Wine runs them.
FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
    gcc-mingw-w64-x86-64-posix g++-mingw-w64-x86-64-posix wine64 wine \
    cmake ninja-build git ca-certificates libsimde-dev python3 \
  && rm -rf /var/lib/apt/lists/*
# The programs need libwinpthread-1.dll.
ENV CMAKE_GENERATOR=Ninja WINEDEBUG=-all WINEPATH=Z:\\usr\\x86_64-w64-mingw32\\lib
