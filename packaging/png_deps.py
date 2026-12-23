"""Build the two optional static libraries used by the release CLI."""

import argparse
import hashlib
import os
import shutil
import subprocess
import tarfile
import tempfile
import urllib.request
from pathlib import Path

# Upstream release checksums from zlib.net and libpng.org/pub/png/libpng.html.
SOURCES = {
    "zlib": (
        "https://zlib.net/zlib-1.4.tar.gz",
        "02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584",
    ),
    "libpng": (
        "https://downloads.sourceforge.net/project/libpng/libpng16/1.6.59/libpng-1.6.59.tar.xz",
        "d80dd2a38a37f803cb9b6ac7b14bd6e74ddc3b654780a8380bdf93523fdb4389",
    ),
}


def get_source(cache: Path, work: Path, name: str) -> Path:
    url, digest = SOURCES[name]
    archive = cache / url.rsplit("/", 1)[-1]
    if not archive.is_file():
        with urllib.request.urlopen(url, timeout=90) as response:
            data = response.read()
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError(f"Unexpected download for {name}")
        archive.write_bytes(data)
    if hashlib.sha256(archive.read_bytes()).hexdigest() != digest:
        raise ValueError(f"Unexpected checksum for {archive}")
    with tarfile.open(archive) as source:
        source.extractall(work, filter="data")
    return work / archive.name.split(".tar.")[0]


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--prefix", type=Path, required=True, help="dedicated installation directory"
    )
    parser.add_argument("--cache", type=Path, default=Path(".work/png-downloads"))
    parser.add_argument(
        "--windows", action="store_true", help="use LLVM-MinGW at MINGW_ROOT"
    )
    args = parser.parse_args()
    prefix = args.prefix.resolve()
    prefix.mkdir(exist_ok=True, parents=True)
    args.cache.mkdir(exist_ok=True, parents=True)
    notices = prefix / "licenses"
    notices.mkdir(exist_ok=True)
    flags = [
        "-G",
        "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        "-DCMAKE_POSITION_INDEPENDENT_CODE=ON",
        "-DCMAKE_INSTALL_LIBDIR=lib",
        f"-DCMAKE_INSTALL_PREFIX={prefix}",
    ]
    if args.windows:
        toolchain = Path(os.environ["MINGW_ROOT"]).resolve() / "bin"
        cc = toolchain / "x86_64-w64-mingw32-clang"
        flags += [
            "-DCMAKE_SYSTEM_NAME=Windows",
            "-DCMAKE_C_FLAGS=-fstack-protector-strong -mguard=cf",
            "-DCMAKE_CXX_FLAGS=-fstack-protector-strong -mguard=cf",
            "-DCMAKE_SYSTEM_PROCESSOR=x86_64",
            f"-DCMAKE_C_COMPILER={cc}",
            f"-DCMAKE_CXX_COMPILER={cc}++",
            f"-DCMAKE_RC_COMPILER={toolchain / 'x86_64-w64-mingw32-windres'}",
        ]

    with tempfile.TemporaryDirectory(dir=prefix.parent) as temp:
        work = Path(temp)
        zlib = prefix / "lib" / ("libzs.a" if args.windows else "libz.a")
        for name, options in [
            ("zlib", ["-DZLIB_BUILD_TESTING=OFF", "-DZLIB_BUILD_SHARED=OFF"]),
            (
                "libpng",
                [
                    "-DPNG_SHARED=OFF",
                    "-DPNG_STATIC=ON",
                    "-DPNG_TESTS=OFF",
                    "-DPNG_TOOLS=OFF",
                    f"-DZLIB_INCLUDE_DIR={prefix / 'include'}",
                    f"-DZLIB_LIBRARY={zlib}",
                ],
            ),
        ]:
            src = get_source(args.cache, work, name)
            build = work / f"build-{name}"
            subprocess.run(
                ["cmake", "-S", src, "-B", build, *flags, *options], check=True
            )
            subprocess.run(
                ["cmake", "--build", build, "--target", "install"], check=True
            )
            shutil.copyfile(src / "LICENSE", notices / f"{name}-LICENSE.txt")
        for library in (zlib, prefix / "lib/libpng16.a"):
            if not library.is_file():
                raise FileNotFoundError(library)
    print(f"Built PNG dependencies in {prefix}")


if __name__ == "__main__":
    main()
