# The tools for the musl job of tests/all.sh.
FROM alpine:3.22
RUN apk add --no-cache clang lld gcc g++ musl-dev cmake ninja git bash \
    libpng-dev zlib-dev pkgconf python3
ENV CMAKE_GENERATOR=Ninja
