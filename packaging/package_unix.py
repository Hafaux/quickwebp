"""Package a relocatable CMake release prefix for Linux or macOS."""

import argparse
import gzip
import hashlib
import shutil
import tarfile
import tempfile
from pathlib import Path

from guides import ROOT, write_guides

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
        "lib/cmake/QuickWebP/QuickWebPConfigVersion.cmake",
        "lib/cmake/QuickWebP/QuickWebPTargets.cmake",
        "lib/cmake/QuickWebP/QuickWebPTargets-release.cmake",
        "share/doc/QuickWebP/NOTICE",
        "share/doc/QuickWebP/LICENSE",
    ]
    if platform == "Linux-x64":
        expected.append("share/doc/QuickWebP/SIMDe-LICENSE.txt")
        if (prefix / "lib/_qw_cpu.so").is_file():
            expected.append("lib/_qw_cpu.so")
            for level in ("v2", "v3"):
                for lib in ("quickwebp", "quicksprites"):
                    expected.append(f"lib/glibc-hwcaps/x86-64-{level}/lib{lib}.so")

    dest.mkdir(parents=True, exist_ok=True)
    name = f"QuickWebP-{platform}"
    target = dest / f"{name}.tar.gz"
    with tempfile.TemporaryDirectory(dir=dest) as work:
        root = Path(work) / name
        # Follow the installed soname links, never pick up stale versions
        # or unrelated files from a shared prefix.
        prefix = prefix.resolve(strict=True)
        for name_in_prefix in expected:
            path = prefix / name_in_prefix
            if not path.resolve(strict=True).is_relative_to(prefix):
                raise ValueError(f"Outside the install prefix: {path}")
            folder = root / path.parent.relative_to(prefix)
            folder.mkdir(parents=True, exist_ok=True)
            while path.is_symlink():
                link = path.readlink()
                if link.is_absolute() or link.name != str(link):
                    raise ValueError(f"Expected a relative soname link: {path}")
                (folder / path.name).symlink_to(link)
                path = path.with_name(link.name)
            shutil.copy2(path, folder / path.name)
        for dependency in ("libpng", "zlib"):
            notice = dependency + "-LICENSE.txt"
            shutil.copyfile(
                png / "licenses" / notice, root / "share/doc/QuickWebP" / notice
            )
        for module in ("quickwebp.py", "quicksprites.py"):
            shutil.copyfile(ROOT / "bindings/python" / module, root / module)
        for file in (
            "SECURITY.md",
            "tests/check_buffers.py",
            "tests/check_codec.py",
            "tests/check_link.c",
            "tests/native/embedding.c",
            "tests/check_sprites.py",
            "examples/sprites/demo.py",
            "examples/sprites/index.html",
            "cli/tests/check_cli.py",
        ):
            (root / file).parent.mkdir(exist_ok=True, parents=True)
            shutil.copyfile(ROOT / file, root / file)
        (root / "_quickwebp").symlink_to("lib", target_is_directory=True)
        write_guides(root, windows=False)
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

See [command options](CLI.md) for all formats, presets and limits.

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
python3 tests/check_sprites.py --short
python3 cli/tests/check_cli.py bin/quickwebp
```

See the [codec guide](CODEC.md), [sprite guide](SPRITES.md) and
[offline example](examples/sprites/index.html).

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
        with gzip.GzipFile(output, "wb", mtime=0) as compressed:
            with tarfile.open(mode="w", fileobj=compressed) as archive:
                archive.add(root, arcname=root.name, filter=portable_member)
        output.replace(target)
    return target


def portable_member(item: tarfile.TarInfo) -> tarfile.TarInfo:
    item.mtime = item.uid = item.gid = 0
    item.pax_headers.pop("mtime", None)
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
