"""Build Apple Silicon libraries, then test the Python and C APIs from the ZIP."""

import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

from distribute import OUT, PROJECT, ROOT, digest, write

FILES = (
    "LICENSE",
    "NOTICE",
    "SECURITY.md",
    "third_party/libwebp/COPYING",
    "third_party/libwebp/PATENTS",
    "third_party/libwebp/AUTHORS",
    "quickwebp.py",
    "quicksprites.py",
    "native/wll.h",
    "sprites/quicksprites.h",
    "tests/check_codec.py",
    "tests/check_buffers.py",
    "tests/check_link.c",
    ".cache/tuned.dylib",
    ".cache/quicksprites.dylib",
    ".cache/_qs_collect.abi3.so",
    "sprites/README.md",
    "sprites/demo.py",
    "sprites/example.html",
    "sprites/check.py",
)


def build(folder, baseline):
    """Keep package builds independent of the checkout's existing libraries."""
    for path in ("native", "sprites", "lossy", "third_party"):
        shutil.copytree(
            ROOT / path, folder / path, ignore=shutil.ignore_patterns("__pycache__")
        )
    (folder / "workbench/windows").mkdir(parents=True)
    for name in (
        "workbench/windows/quickwebp.def",
        "bridge.c",
        "quickwebp.py",
        "quicksprites.py",
        "toolchain.sh",
        "build-native.sh",
        "build-sprites.sh",
    ):
        shutil.copy2(ROOT / name, folder / name)
    env = dict(os.environ, PYTHON=sys.executable)
    env["QUICKWEBP_CPU"] = "apple-m1" if baseline else "native"
    env["MACOSX_DEPLOYMENT_TARGET"] = (
        "11.0" if baseline else ".".join(platform.mac_ver()[0].split(".")[:2])
    )
    for script in ("build-native.sh", "build-sprites.sh"):
        subprocess.run(["./" + script], cwd=folder, env=env, check=True)
    return env["MACOSX_DEPLOYMENT_TARGET"]


def package(target, demo, baseline, lossy_only=False):
    if sys.platform != "darwin" or platform.machine() != "arm64":
        raise RuntimeError("Run on the Apple Silicon host used for the build")
    cpu = subprocess.check_output(
        ["sysctl", "-n", "machdep.cpu.brand_string"], text=True
    ).strip()
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=target.parent) as place:
        folder = Path(place)
        minimum = build(folder, baseline)
        contents = {
            name: (folder if name.startswith(".cache/") else ROOT)
            .joinpath(name)
            .read_bytes()
            for name in FILES
        }
        if demo is None:
            demo = folder / "example"
            subprocess.run(
                [
                    sys.executable,
                    "-I",
                    "-B",
                    "-S",
                    "sprites/demo.py",
                    "--out",
                    "example",
                ],
                cwd=folder,
                check=True,
            )
        for name in ("pickups.json", "pickups.webp", "upright.webp"):
            contents["example/" + name] = (demo / name).read_bytes()
        for name in FILES:
            if not name.startswith(".cache/"):
                continue
            lib = folder / name
            links = subprocess.check_output(["otool", "-L", str(lib)], text=True)
            for record in links.splitlines()[1:]:
                dep = record.strip().partition(" (")[0]
                if not dep.startswith(("/usr/lib/", "/System/Library/", "@rpath/")):
                    raise RuntimeError(f"Unexpected dependency in {name} ({dep})")
            headers = subprocess.check_output(["otool", "-l", str(lib)], text=True)
            if not re.search(rf"\bminos\s+{re.escape(minimum)}(?:\.0)?\s", headers):
                raise RuntimeError(f"Unexpected deployment target for {name}")
    processor = "Apple Silicon (M1 target)" if baseline else cpu
    intro = f"""# QuickWebP and QuickSprites for macOS

Built for {processor}, targeting macOS {minimum} or later. Tested on {cpu}
running macOS {platform.mac_ver()[0]}. This build has no Apple notarization.
Keep the hidden `.cache` directory beside both Python files. It contains the
native libraries.

In the extracted QuickWebP directory, use an arm64 build of Python 3.10 or later.

```sh
python3 tests/check_codec.py
python3 sprites/check.py --short
python3 sprites/demo.py --out my-example
```

```python
from pathlib import Path
from quicksprites import Atlas, Surface

folder = Path("example")
atlas = Atlas.from_metadata((folder / "pickups.webp").read_bytes(),
                            (folder / "pickups.json").read_bytes())
out = Surface(160, 96)
atlas.draw_many(out, [("turbo", 4, 8), ("prism", 36, 18, 90)])
Path("scene.webp").write_bytes(out.to_webp())
```

For a standalone C example with the Apple command line tools, run

```sh
clang -std=c11 -Inative -Isprites tests/check_link.c .cache/*.dylib -Wl,-rpath,@loader_path/.cache -o check-link
./check-link
```

Open `sprites/example.html` for a local interactive example. The usage
sections of `sprites/README.md` explain automatic packing, layers, filters
and transparency. Build scripts and benchmark controls are in the separate
source archive. Use trusted inputs. QuickWebP reads VP8 and VP8L stills.
The default fast mode and compact mode preserve all straight RGBA8 bytes.
Use `mode="lossy"` for fast VP8 saves or `mode="lossy-compact"` to favor
smaller files. Both preserve alpha exactly. Quality defaults to 75 and accepts
integers from 0 to 100. Even quality 100 can change RGB. The code includes
modified versions of WLL and libwebp.
See `LICENSE` and `NOTICE` for attribution and licensing.
"""
    contents["README.md"] = intro.encode()
    contents["sprites/README.md"] = (
        contents["sprites/README.md"]
        .split(b"## Reproduce the checks and timings")[0]
        .rstrip()
        + b"\n"
    )
    for name, data in contents.items():
        if re.search(rb"/(?:Users|Volumes)/", data):
            raise RuntimeError(f"Local path in {name}")
    with tempfile.TemporaryDirectory(dir=target.parent) as place:
        tmp = Path(place)
        archive = tmp / target.name
        manifest = {k: hashlib.sha256(v).hexdigest() for k, v in contents.items()}
        with zipfile.ZipFile(archive, "w") as out:
            for name, data in sorted(contents.items()):
                write(out, name, data, name.endswith((".dylib", ".so")))
            write(
                out,
                "SHA256SUMS.txt",
                "".join(f"{h}  {n}\n" for n, h in sorted(manifest.items())).encode(),
            )
        with zipfile.ZipFile(archive) as zip_file:
            zip_file.extractall(tmp)
        root = tmp / PROJECT
        for key, h in manifest.items():
            if digest(root / key) != h:
                raise RuntimeError(f"Bad extraction for {key}")
        subprocess.run(
            [
                "clang",
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-Inative",
                "-Isprites",
                "tests/check_link.c",
                ".cache/tuned.dylib",
                ".cache/quicksprites.dylib",
                "-Wl,-rpath,@loader_path/.cache",
                "-o",
                "check-link",
            ],
            cwd=root,
            check=True,
        )
        subprocess.run(["./check-link"], cwd=root, check=True)
        checks = [
            ("tests/check_codec.py", []),
            ("sprites/check.py", ["--require-accelerator"]),
        ]
        if lossy_only:
            for _, opts in checks:
                opts.append("--lossy-only")
        else:
            checks.append(("tests/check_buffers.py", []))
            checks.append(("sprites/demo.py", ["--out", "fresh"]))
        for script, opts in checks:
            subprocess.run(
                [sys.executable, "-I", "-B", "-S", script, *opts],
                cwd=root,
                check=True,
            )
        if not lossy_only:
            for key in ("pickups", "upright"):
                if (
                    digest(root / f"fresh/{key}.webp")
                    != manifest[f"example/{key}.webp"]
                ):
                    raise RuntimeError(f"Rebuilt {key} image differs from the example")
            if json.loads((root / "example/pickups.json").read_text()) != json.loads(
                (root / "fresh/pickups.json").read_text()
            ):
                raise RuntimeError("Rebuilt frame map differs from the example")
        archive.replace(target)
    print(f"{digest(target)}  {target}  ({len(contents)} files)")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--out", type=Path)
    cli.add_argument(
        "--baseline", action="store_true", help="Target Apple M1 and macOS 11"
    )
    cli.add_argument("--demo", type=Path, help="Compare against a saved demo")
    cli.add_argument(
        "--lossy-only",
        action="store_true",
        help="Limit Python runtime checks to both lossy presets and VP8 sprite export",
    )
    args = cli.parse_args()
    suffix = "" if args.baseline else "-native"
    package(
        args.out or OUT / f"QuickWebP-Mac-arm64{suffix}.zip",
        args.demo,
        args.baseline,
        args.lossy_only,
    )
