"""Cross-build the Windows x64 CLI and C library with LLVM-MinGW."""

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parent.parent


def build(root, build_dir, png):
    sys.path.insert(0, str(HERE.parent))
    from guides import write_guides

    simde = Path(os.environ["SIMDE_ROOT"]).resolve()
    for args, expected in (
        (["rev-parse", "HEAD"], "2a00b791016f71a2f49e2a51553e53987ad28a58"),
        (["status", "--porcelain", "--", "simde", "COPYING"], ""),
    ):
        if (
            subprocess.check_output(["git", *args], cwd=simde, text=True).strip()
            != expected
        ):
            raise ValueError(f"Expected clean SIMDe v0.8.4 at {simde}")
    subprocess.run(
        [
            "cmake",
            "-G",
            "Ninja",
            "-S",
            PROJECT,
            "-B",
            build_dir,
            "--toolchain",
            HERE / "llvm-mingw.cmake",
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_INSTALL_LIBDIR=lib",
            "-DQUICKWEBP_BUILD_TESTS=OFF",
            "-DQUICKWEBP_CLI_PNG=ON",
            "-DQUICKWEBP_CLI_JPEG=ON",
            f"-Dlibjpeg-turbo_DIR={png / 'lib/cmake/libjpeg-turbo'}",
            f"-DPNG_PNG_INCLUDE_DIR={png / 'include'}",
            f"-DPNG_LIBRARY={png / 'lib/libpng16.a'}",
            f"-DZLIB_INCLUDE_DIR={png / 'include'}",
            f"-DZLIB_LIBRARY={png / 'lib/libzs.a'}",
        ],
        check=True,
    )
    subprocess.run(["cmake", "--build", build_dir], check=True)
    subprocess.run(["cmake", "--install", build_dir, "--prefix", root], check=True)
    docs = root / "share/doc/QuickWebP"
    if not (docs / "SIMDe-LICENSE.txt").is_file():
        raise ValueError("Set SIMDE_ROOT to a SIMDe checkout containing COPYING")
    mingw = Path(os.environ["MINGW_ROOT"])
    shutil.copyfile(mingw / "LICENSE.TXT", docs / "LLVM-LICENSE.txt")
    for path in (mingw / "x86_64-w64-mingw32/share/mingw32").glob("COPYING*"):
        shutil.copyfile(path, docs / path.name)
    for name in ("libpng-LICENSE.txt", "zlib-LICENSE.txt", "libjpeg-turbo-LICENSE.txt"):
        shutil.copyfile(png / "licenses" / name, docs / name)
    (docs / "SECURITY.md").replace(root / "SECURITY.md")
    write_guides(root, windows=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dest", type=Path, default=PROJECT / ".work/windows/release")
    parser.add_argument(
        "--png-root",
        type=Path,
        required=True,
        help="CLI dependency prefix from png_deps.py",
    )
    opts = parser.parse_args()
    if not os.environ.get("MINGW_ROOT"):
        parser.error("Set MINGW_ROOT to an unpacked LLVM-MinGW toolchain")
    if not os.environ.get("SIMDE_ROOT"):
        parser.error("Set SIMDE_ROOT to a SIMDe 0.8.4 checkout")
    opts.dest.mkdir(exist_ok=True, parents=True)
    with tempfile.TemporaryDirectory(dir=opts.dest) as scratch:
        root = Path(scratch) / "QuickWebP-Windows-x64"
        build(root, root.parent / "build", opts.png_root.resolve())
        files = sorted(p for p in root.rglob("*") if p.is_file())
        sums = root / "SHA256SUMS.txt"
        sums.write_text(
            "".join(
                f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(root).as_posix()}\n"
                for p in files
            ),
            encoding="utf-8",
            newline="\n",
        )
        output = root.with_suffix(".zip")
        with zipfile.ZipFile(output, "w") as archive:
            for path in [*files, sums]:
                info = zipfile.ZipInfo(path.relative_to(scratch).as_posix())
                archive.writestr(info, path.read_bytes(), zipfile.ZIP_DEFLATED, 9)
        with zipfile.ZipFile(output) as archive:
            if archive.testzip() is not None:
                raise RuntimeError("Archive verification failed")
        target = output.replace(opts.dest / output.name)
        print(target.name, hashlib.sha256(target.read_bytes()).hexdigest())


if __name__ == "__main__":
    main()
