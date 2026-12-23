"""Optional Windows comparison DLL. All three upstream codecs build from pinned sources."""

import hashlib
import json
import os
import shutil
import subprocess
import tarfile
import tempfile
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parent.parent
ROOT = PROJECT / ".work/windows"
TRIPLE = "x86_64-pc-windows-gnullvm"
SOURCES = {
    "wll": "https://codeload.github.com/NovelAI/wll/tar.gz/62546cf5a09a7da8af0c5e1b62905c63e504851f",
    "wpd": "https://codeload.github.com/halidecx/wpd/tar.gz/32db2ea1759d2ebf05b6c38bc0d99d84b5876c17",
    "libwebp": "https://storage.googleapis.com/downloads.webmproject.org/releases/webp/libwebp-1.6.0.tar.gz",
}


def fetch(name, url, directory):
    archive = name + ".tar.gz"
    pins = "inputs.sha256" if name == "libwebp" else "references.sha256"
    (digest,) = (
        line.split()[0]
        for line in (PROJECT / "benchmarks/native/pins" / pins).read_text().splitlines()
        if line.endswith("  " + archive)
    )
    path = PROJECT / ".cache" / archive
    if not path.is_file():
        path = ROOT / archive
        if not path.is_file():
            with urllib.request.urlopen(url, timeout=90) as response:
                data = response.read()
            if hashlib.sha256(data).hexdigest() != digest:
                raise ValueError(f"Unexpected download for {archive}")
            path.write_bytes(data)
    if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
        raise ValueError(f"Checksum mismatch for {path}")
    unpacked = directory / name
    with tarfile.open(path) as tar:
        tar.extractall(unpacked, filter="data")
    (root,) = unpacked.iterdir()
    return root


def notices(src, directory, env):
    directory.mkdir(exist_ok=True, parents=True)
    for project, files in [
        ("libwebp", ["COPYING", "PATENTS"]),
        ("wll", ["LICENSE", "NOTICE"]),
        ("wpd", ["LICENSE"]),
    ]:
        for name in files:
            shutil.copyfile(src[project] / name, directory / f"{project}-{name}.txt")
    manifest = src["wpd"] / "capi/Cargo.toml"
    details = subprocess.check_output(
        [
            "cargo",
            "metadata",
            "--format-version",
            "1",
            "--filter-platform",
            TRIPLE,
            "--locked",
            "--manifest-path",
            manifest,
        ],
        env=env,
    )
    for p in json.loads(details)["packages"]:
        if p["name"] in ("fearless_simd", "zerocopy"):
            for f in Path(p["manifest_path"]).parent.glob("LICENSE*"):
                shutil.copyfile(f, directory / (p["name"] + "-" + f.name + ".txt"))
    sysroot = subprocess.check_output(
        ["rustc", "--print", "sysroot"], env=env, text=True
    ).strip()
    rust = Path(sysroot) / "share/doc/rust"
    shutil.copyfile(rust / "COPYRIGHT-library.html", directory / "rust-library.html")
    for f in (rust / "licenses").glob("*.txt"):
        shutil.copyfile(f, directory / ("rust-" + f.name))
    (directory / "upstream.json").write_text(
        json.dumps(SOURCES, indent=2) + "\n", encoding="utf-8"
    )


def build(dest, isa, cc):
    # Re-extract the sources, including upstream build definitions, for every build.
    # Object and download caches stay on the selected build volume.
    with tempfile.TemporaryDirectory(dir=ROOT, prefix="src-") as tmp:
        src = {name: fetch(name, url, Path(tmp)) for name, url in SOURCES.items()}
        env = os.environ.copy()
        env["PATH"] = str(Path(cc).parent) + os.pathsep + env["PATH"]
        env["CARGO_TARGET_X86_64_PC_WINDOWS_GNULLVM_LINKER"] = str(cc)
        cargo_dir = ROOT / ("compare-rust-" + isa)
        env["CARGO_TARGET_DIR"] = str(cargo_dir.resolve())
        flags = ["--remap-path-prefix=" + str(Path(tmp).resolve()) + "=sources"]
        if os.environ.get("CARGO_HOME"):
            flags += [
                "--remap-path-prefix="
                + str(Path(os.environ["CARGO_HOME"]).resolve())
                + "=cargo"
            ]
        flags += ["-C", "target-feature=+" + isa]
        env["CARGO_ENCODED_RUSTFLAGS"] = "\x1f".join(flags)

        def run(*cmd):
            subprocess.run(cmd, check=True, env=env)

        webp = Path(tmp) / "build"
        tools = "EXTRAS ANIM_UTILS CWEBP DWEBP GIF2WEBP IMG2WEBP VWEBP WEBPINFO WEBPMUX"
        run(
            "cmake",
            "-G",
            "Ninja",
            "-S",
            src["libwebp"],
            "-B",
            webp,
            "-DCMAKE_SYSTEM_NAME=Windows",
            "-DCMAKE_SYSTEM_PROCESSOR=x86_64",
            "-DCMAKE_C_COMPILER=" + Path(cc).as_posix(),
            "-DCMAKE_RC_COMPILER=x86_64-w64-mingw32-windres",
            "-DCMAKE_C_FLAGS=-m" + isa,
            "-DCMAKE_BUILD_TYPE=Release",
            *("-DWEBP_BUILD_" + key + "=OFF" for key in tools.split()),
            *(
                "-DCMAKE_DISABLE_FIND_PACKAGE_" + name + "=ON"
                for name in ["PNG", "JPEG", "TIFF"]
            ),
        )
        run("cmake", "--build", webp, "--target", "webp", "sharpyuv")
        run(
            "cargo",
            "build",
            "--manifest-path",
            src["wpd"] / "capi/Cargo.toml",
            "--release",
            "--locked",
            "--target",
            TRIPLE,
        )
        wll = src["wll"] / "src"
        dll = dest / "compare.dll"
        run(
            cc,
            "-O3",
            "-m" + isa,
            "-std=c11",
            "-DWPD_STATIC",
            f"-ffile-prefix-map={PROJECT}=.",
            f"-ffile-prefix-map={tmp}=sources",
            "-static",
            "-shared",
            "-s",
            "-Wl,--no-insert-timestamp",
            "-I",
            wll,
            "-I",
            src["wpd"] / "include",
            "-I",
            src["libwebp"] / "src",
            HERE / "compare.c",
            HERE / "compare.def",
            *sorted(wll.glob("*.c")),
            webp / "libwebp.a",
            webp / "libsharpyuv.a",
            cargo_dir / TRIPLE / "release/libwpd_capi.a",
            "-lwinpthread",
            "-lws2_32",
            "-luserenv",
            "-lntdll",
            "-lbcrypt",
            "-lsynchronization",
            "-o",
            dll,
        )
        notices(src, dest / "comparison-notices", env)
        shutil.copyfile(HERE / "speed.py", dest / "speed.py")
        print(dll.name, hashlib.sha256(dll.read_bytes()).hexdigest())
