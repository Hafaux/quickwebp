"""Build and package a Windows x64 distribution with automatic CPU selection in Python."""

import argparse
import hashlib
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parent.parent
TARGET = PROJECT / ".work/windows"


def distribute(variants, dest, compare):
    name = "QuickWebP-Windows-x64" + ("-benchmark" if compare else "")
    target = dest / (name + ".zip")
    with tempfile.TemporaryDirectory(dir=dest) as scratch:
        package = Path(scratch) / name
        for isa in ("sse2", "ssse3", "avx2"):
            src = variants / isa
            out = package if isa == "sse2" else package / isa
            out.mkdir(parents=True, exist_ok=True)
            selected = [
                "quickwebp.dll",
                "quickwebp.exe",
                "codec-api.exe",
                "quicksprites.dll",
                "boundaries.exe",
                "check-link.exe",
                "embedding.exe",
                "libquickwebp.dll.a",
                "libquicksprites.dll.a",
            ]
            if compare:
                selected.append("compare.dll")
            if isa == "sse2":
                selected += [
                    "quickwebp.py",
                    "quicksprites.py",
                    "_qw_cpu.dll",
                    "_qs_collect.pyd",
                    "quicksprites.h",
                    "check_sprites.py",
                    "sprite_demo.py",
                    "example.html",
                    "SPRITES.md",
                    "README.md",
                    "wll.h",
                    "check.py",
                    "check_buffers.py",
                    "check_cli.py",
                    "CLI.md",
                    "CODEC.md",
                    "SECURITY.md",
                    "check_link.c",
                    "embedding.c",
                    "LICENSE",
                    "NOTICE",
                    *[
                        p.name
                        for p in src.iterdir()
                        if p.name.startswith("COPYING")
                        or p.name.endswith("-LICENSE.txt")
                    ],
                ]
                if compare:
                    selected.append("speed.py")
                    shutil.copytree(
                        src / "comparison-notices", out / "comparison-notices"
                    )
            for filename in selected:
                shutil.copyfile(src / filename, out / filename)
        files = sorted(p for p in package.rglob("*") if p.is_file())
        sums = package / "SHA256SUMS.txt"
        sums.write_text(
            "".join(
                f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p.relative_to(package).as_posix()}\n"
                for p in files
            ),
            encoding="utf-8",
        )
        with zipfile.ZipFile(
            Path(scratch) / target.name,
            "w",
            compression=zipfile.ZIP_DEFLATED,
            compresslevel=9,
        ) as z:
            for p in [*files, sums]:
                info = zipfile.ZipInfo(
                    p.relative_to(scratch).as_posix(), (2026, 1, 1, 0, 0, 0)
                )
                info.compress_type = zipfile.ZIP_DEFLATED
                z.writestr(info, p.read_bytes())
        with zipfile.ZipFile(Path(scratch) / target.name) as z:
            if z.testzip() is not None:
                raise RuntimeError("Archive verification failed")
        (Path(scratch) / target.name).replace(target)
    print(target.name, hashlib.sha256(target.read_bytes()).hexdigest())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dest", type=Path, default=TARGET / "release")
    parser.add_argument("--png-root", type=Path, help="PNG prefix from png_deps.py")
    parser.add_argument(
        "--compare", action="store_true", help="also package the native benchmark"
    )
    opts = parser.parse_args()
    opts.dest.mkdir(exist_ok=True, parents=True)
    # Do not let files left by a previous release leak into this one.
    with tempfile.TemporaryDirectory(dir=opts.dest) as scratch:
        build(opts, Path(scratch))


def build(opts, variants):
    for isa in ("sse2", "ssse3", "avx2"):
        subprocess.run(
            [
                sys.executable,
                HERE / "build.py",
                "--isa",
                isa,
                "--dest",
                variants / isa,
                *(["--compare"] if opts.compare else []),
                *(["--png-root", opts.png_root] if opts.png_root else []),
            ],
            check=True,
        )
    distribute(variants, opts.dest, False)
    if opts.compare:
        distribute(variants, opts.dest, True)


if __name__ == "__main__":
    main()
