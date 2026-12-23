"""Package a relocatable CMake release prefix for Linux or macOS."""

import argparse
import hashlib
import shutil
import tarfile
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PLATFORMS = {
    "Mac-arm64": "Apple Silicon, M1 instruction set, macOS 11 or later",
    "Mac-M6": "Apple M6, macOS 27.2 or later",
    "Linux-arm64": "Linux AArch64, glibc 2.34 or later",
    "Linux-x64": "Linux x86-64, glibc 2.34 or later",
}


def package(prefix: Path, png: Path, platform: str, dest: Path) -> Path:
    suffix = "dylib" if platform.startswith("Mac-") else "so"
    expected = [
        "bin/quickwebp",
        f"lib/libquickwebp.{suffix}",
        f"lib/libquicksprites.{suffix}",
        "lib/_qs_collect.abi3.so",
        "include/quickwebp/wll.h",
        "include/quickwebp/quicksprites.h",
        "lib/cmake/QuickWebP/QuickWebPConfig.cmake",
        "share/doc/QuickWebP/NOTICE",
        "share/doc/QuickWebP/libwebp-COPYING.txt",
    ]
    if platform.startswith("Linux"):
        expected.append("share/doc/QuickWebP/BlocksRuntime-LICENSE.txt")
    if platform == "Linux-x64":
        expected.extend(("lib/_qw_cpu.so", "share/doc/QuickWebP/SIMDe-LICENSE.txt"))
        for level in ("v2", "v3"):
            for lib in ("quickwebp", "quicksprites"):
                expected.append(f"lib/glibc-hwcaps/x86-64-{level}/lib{lib}.so")

    dest.mkdir(parents=True, exist_ok=True)
    name = f"QuickWebP-{platform}"
    target = dest / f"{name}.tar.gz"
    with tempfile.TemporaryDirectory(dir=dest) as work:
        root = Path(work) / name
        shutil.copytree(prefix, root, symlinks=True)
        for path in expected:
            if not (root / path).is_file():
                raise FileNotFoundError(root / path)
        for dependency in ("libpng", "zlib"):
            notice = dependency + "-LICENSE.txt"
            shutil.copyfile(
                png / "licenses" / notice, root / "share/doc/QuickWebP" / notice
            )
        for file in (
            "quickwebp.py",
            "quicksprites.py",
            "SECURITY.md",
            "tests/check_buffers.py",
            "tests/check_codec.py",
            "tests/check_link.c",
            "sprites/check.py",
            "sprites/demo.py",
            "cli/tests/check_cli.py",
        ):
            (root / file).parent.mkdir(exist_ok=True, parents=True)
            shutil.copyfile(ROOT / file, root / file)
        (root / "_quickwebp").symlink_to("lib", target_is_directory=True)
        guide = (ROOT / "cli/README.md").read_text().partition("## Build and test")[0]
        guide = guide.replace("../native/wll.h", "../include/quickwebp/wll.h")
        (root / "cli/README.md").write_text(guide.rstrip() + "\n")
        (root / "README.md").write_text(
            f"""# QuickWebP for {PLATFORMS[platform]}

Extract the whole archive. Keep the directory layout and symbolic links intact.
This experimental build is for [trusted images](SECURITY.md).

## Command line

```sh
bin/quickwebp --version
bin/quickwebp encode input.png image.webp
bin/quickwebp decode image.webp output.png
```

See [command options](cli/README.md) for all formats, presets and limits.

## C and CMake

Point `CMAKE_PREFIX_PATH` at this directory and use
`find_package(QuickWebP CONFIG REQUIRED)`. Link `QuickWebP::quickwebp` for
the codec and `QuickWebP::quicksprites` for compositing. See
[the example](tests/check_link.c) and the [headers](include/quickwebp).

## Python

Use Python 3.10 or later from this directory. The separate wheel supports
installation into a virtual environment. Run the included checks here with
no extra Python packages.

```sh
python3 tests/check_codec.py
python3 tests/check_buffers.py
python3 sprites/check.py --short
python3 cli/tests/check_cli.py bin/quickwebp
```

The [licenses and notices](share/doc/QuickWebP) accompany the binaries.
"""
        )
        entries = []
        for path in sorted(root.rglob("*")):
            if path.is_symlink():
                if not path.resolve(strict=True).is_relative_to(root.resolve()):
                    raise ValueError(f"Outside the distribution: {path}")
            elif path.is_file():
                digest = hashlib.sha256(path.read_bytes()).hexdigest()
                entries.append(f"{digest}  {path.relative_to(root).as_posix()}\n")
        (root / "SHA256SUMS.txt").write_text("".join(entries))
        output = Path(work) / target.name
        with tarfile.open(output, "w:gz") as archive:
            archive.add(root, arcname=root.name, filter=portable_member)
        output.replace(target)
    return target


def portable_member(item: tarfile.TarInfo) -> tarfile.TarInfo:
    item.uid = item.gid = 0
    item.uname = item.gname = ""
    return item


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--prefix", type=Path, required=True, help="clean CMake installation"
    )
    parser.add_argument(
        "--png-root", type=Path, required=True, help="prefix from png_deps.py"
    )
    parser.add_argument("--platform", choices=PLATFORMS, required=True)
    parser.add_argument("--dest", type=Path, default=ROOT / ".work/release")
    args = parser.parse_args()
    print(package(args.prefix, args.png_root, args.platform, args.dest))
