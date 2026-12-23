"""Build the Windows x64 libraries, command-line tool and linked checks."""

import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parent.parent
PLATFORM = PROJECT / "platform/windows"

SIMDE = "2a00b791016f71a2f49e2a51553e53987ad28a58"
PYWIN = "0eb85c2dfccccf1b17352de4c397f69194035b7d37149eacc16f1147d93de3b8"


def run(*args, **kwargs):
    subprocess.run(args, check=True, **kwargs)


def output(*args, **kwargs):
    return subprocess.check_output(args, text=True, **kwargs).strip()


def build_collector(cc, dest, flags):
    """Build the optional batch accelerator against Python's stable ABI."""
    cache = PROJECT / ".work/windows/dev"
    cache.mkdir(parents=True, exist_ok=True)
    package = cache / "python.3.12.10.nupkg"
    if not package.exists():
        url = f"https://api.nuget.org/v3-flatcontainer/python/3.12.10/{package.name}"
        with urllib.request.urlopen(url, timeout=120) as response:
            data = response.read()
        if hashlib.sha256(data).hexdigest() != PYWIN:
            raise ValueError("Unexpected Python developer package")
        package.write_bytes(data)
    if hashlib.sha256(package.read_bytes()).hexdigest() != PYWIN:
        raise ValueError(f"Expected original {package}")
    with tempfile.TemporaryDirectory(dir=cache) as tmp, zipfile.ZipFile(package) as z:
        for name in z.namelist():
            if name.startswith("tools/include/") or name in (
                "tools/libs/python3.lib",
                "tools/LICENSE.txt",
            ):
                z.extract(name, tmp)
        dev = Path(tmp) / "tools"
        run(
            cc,
            *flags,
            "-shared",
            "-I",
            PROJECT / "sprites",
            "-isystem",
            dev / "include",
            PROJECT / "sprites/python/collect.c",
            dev / "libs/python3.lib",
            dest / "libquicksprites.dll.a",
            "-o",
            dest / "_qs_collect.pyd",
        )
        shutil.copyfile(dev / "LICENSE.txt", dest / "Python-LICENSE.txt")


def headers(directory):
    simde = Path(os.environ.get("SIMDE_ROOT", directory / "simde")).resolve()
    if not simde.exists():
        run(
            "git",
            "-c",
            "advice.detachedHead=false",
            "clone",
            "--quiet",
            "--depth=1",
            "--branch",
            "v0.8.4",
            "https://github.com/simd-everywhere/simde.git",
            simde,
        )
    if output("git", "rev-parse", "HEAD", cwd=simde) != SIMDE or output(
        "git", "status", "--porcelain", "--", "simde", "COPYING", cwd=simde
    ):
        raise ValueError(f"Expected clean SIMDe v0.8.4 at {simde}")
    return simde


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dest", type=Path, default=PROJECT / ".work/windows/bin")
    parser.add_argument("--isa", choices=["sse2", "ssse3", "avx2"], default="sse2")
    parser.add_argument(
        "--compare",
        action="store_true",
        help="also build a separate benchmark DLL and runner",
    )
    parser.add_argument("--src", type=Path, default=PROJECT / "native")
    parser.add_argument(
        "--png-root",
        type=Path,
        help="static PNG and zlib prefix built by workbench/png_deps.py",
    )
    args = parser.parse_args()
    dest = args.dest.resolve()
    dest.mkdir(exist_ok=True, parents=True)
    src = args.src.resolve()
    compiler = "x86_64-w64-mingw32-clang"
    toolchain = os.environ.get("MINGW_ROOT")
    cc = shutil.which(
        compiler, path=str(Path(toolchain) / "bin") if toolchain else None
    )
    if not cc:
        parser.error(
            f"Set MINGW_ROOT to an unpacked LLVM-MinGW release, or put {compiler} on PATH"
        )
    print(output(cc, "--version").splitlines()[0])
    simde = headers(PROJECT / ".work/windows")
    dll = dest / "quickwebp.dll"
    implib = dest / "libquickwebp.dll.a"
    exe = dest / "boundaries.exe"
    embedding = dest / "embedding.exe"
    # The test runner must call the exported functions of this exact DLL.
    flags = [
        "-std=c11",
        "-O3",
        f"-ffile-prefix-map={PROJECT}=.",
        f"-ffile-prefix-map={src}=native",
        f"-ffile-prefix-map={simde}=simde",
        "-static",
        "-Wl,--no-insert-timestamp",
        "-s",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-I",
        src,
    ]
    probe = dest / "_qw_cpu.dll"
    run(cc, *flags, "-march=x86-64", "-shared", PLATFORM / "cpu.c", "-o", probe)
    flags.append("-m" + args.isa)
    run(
        cc,
        *flags,
        "-ffp-contract=off",
        "-DNDEBUG",
        "-flto",
        "-I",
        PROJECT,
        "-D_WIN32_WINNT=0x0601",
        "-I",
        PLATFORM,
        "-isystem",
        simde,
        "-shared",
        PLATFORM / "quickwebp.def",
        PLATFORM / "threads.c",
        *(src / Path(name).name if name.startswith("native/") else PROJECT / name
          for name in (src / "sources.txt").read_text().splitlines()),
        PROJECT / "bridge.c",
        "-Xlinker",
        "--out-implib",
        "-Xlinker",
        implib,
        "-o",
        dll,
    )
    command = dest / "quickwebp.exe"
    png_flags = []
    if args.png_root:
        root = args.png_root.resolve()
        png_flags = [
            "-DQUICKWEBP_CLI_PNG",
            "-I",
            root / "include",
            root / "lib/libpng16.a",
            root / "lib/libzs.a",
        ]
        for name in ("libpng", "zlib"):
            notice = name + "-LICENSE.txt"
            shutil.copyfile(root / "licenses" / notice, dest / notice)
    run(
        cc,
        *flags,
        "-municode",
        *sorted((PROJECT / "cli").glob("*.c")),
        implib,
        *png_flags,
        "-o",
        command,
    )
    run(
        cc,
        *flags,
        PROJECT / "tests/native/codec_api.c",
        implib,
        "-o",
        dest / "codec-api.exe",
    )
    run(cc, *flags, PROJECT / "tests/native/boundaries.c", implib, "-o", exe)
    sprite = dest / "quicksprites.dll"
    run(
        cc,
        *flags,
        "-DQS_BUILD",
        "-D_WIN32_WINNT=0x0601",
        "-ffp-contract=off",
        "-shared",
        *sorted((PROJECT / "sprites").glob("*.c")),
        "-Xlinker",
        "--out-implib",
        "-Xlinker",
        dest / "libquicksprites.dll.a",
        "-o",
        sprite,
    )
    build_collector(cc, dest, flags)
    link_check = dest / "check-link.exe"
    run(
        cc,
        *flags,
        "-I",
        PROJECT / "sprites",
        PROJECT / "tests/check_link.c",
        implib,
        dest / "libquicksprites.dll.a",
        "-o",
        link_check,
    )
    run(cc, *flags, PROJECT / "tests/native/embedding.c", implib, "-o", embedding)
    for srcpath, name in [
        (PROJECT / "LICENSE", "LICENSE"),
        (PROJECT / "NOTICE", "NOTICE"),
        (simde / "COPYING", "SIMDe-LICENSE.txt"),
        (src / "wll.h", "wll.h"),
        (PROJECT / "quickwebp.py", "quickwebp.py"),
        (PROJECT / "quicksprites.py", "quicksprites.py"),
        (PROJECT / "sprites/quicksprites.h", "quicksprites.h"),
        (PROJECT / "sprites/check.py", "check_sprites.py"),
        (PROJECT / "sprites/demo.py", "sprite_demo.py"),
        (PROJECT / "sprites/example.html", "example.html"),
        (PROJECT / "tests/check_codec.py", "check.py"),
        (PROJECT / "tests/check_buffers.py", "check_buffers.py"),
        (PROJECT / "cli/tests/check_cli.py", "check_cli.py"),
        (PROJECT / "SECURITY.md", "SECURITY.md"),
        (PROJECT / "tests/check_link.c", "check_link.c"),
    ]:
        shutil.copyfile(srcpath, dest / name)
    cli = (PROJECT / "cli/README.md").read_text(encoding="utf-8")
    (dest / "CLI.md").write_text(
        cli.partition("## Build and test")[0]
        .rstrip()
        .replace("../native/wll.h", "wll.h")
        .replace("../SECURITY.md", "SECURITY.md")
        + "\n",
        encoding="utf-8",
    )
    guide = (HERE / "README.md").read_text(encoding="utf-8")
    (dest / "README.md").write_text(
        guide.replace("../../cli/README.md", "CLI.md")
        .replace("../../sprites/example.html", "example.html")
        .replace("../../sprites/README.md", "SPRITES.md"),
        encoding="utf-8",
    )
    sprites = (PROJECT / "sprites/README.md").read_text(encoding="utf-8")
    (dest / "SPRITES.md").write_text(
        sprites.partition("## Reproduce the checks and timings")[0].rstrip() + "\n",
        encoding="utf-8",
    )
    llvm_license = Path(cc).parent.parent / "LICENSE.TXT"
    if llvm_license.exists():
        shutil.copyfile(llvm_license, dest / "LLVM-LICENSE.txt")
    mingw = Path(cc).parent.parent / "x86_64-w64-mingw32/share/mingw32"
    for path in mingw.glob("COPYING*"):
        shutil.copyfile(path, dest / path.name)
    if args.compare:
        import baselines

        baselines.build(dest, args.isa, cc)
    for p in (dll, sprite, exe, embedding, probe, command):
        print(p.name, hashlib.sha256(p.read_bytes()).hexdigest())
    if os.name == "nt":
        import ctypes

        level = ctypes.CDLL(str(probe)).qw_cpu_level()
        if level < {"sse2": 0, "ssse3": 1, "avx2": 2}[args.isa]:
            print(f"Skipping {args.isa} execution. CPU or OS support is missing.")
            return
        run(embedding, cwd=dest)
        run(exe, cwd=dest)
        run(link_check, cwd=dest)
        run(dest / "codec-api.exe", cwd=dest)
        run(sys.executable, dest / "check_buffers.py", cwd=dest)
        run(sys.executable, dest / "check_cli.py", command, cwd=dest)
        run(sys.executable, dest / "check.py", cwd=dest)
        run(sys.executable, dest / "check_sprites.py", cwd=dest)
        if args.compare:
            run(sys.executable, dest / "speed.py", "--z6", "--check-only", cwd=dest)
            run(sys.executable, dest / "speed.py", "--lossy", "--check-only", cwd=dest)
    else:
        print("Cross-build complete. Run boundaries.exe on x86-64 Windows before use.")


if __name__ == "__main__":
    main()
