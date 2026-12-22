"""Verify or refresh the private VP8 implementation's pinned libwebp sources.

The normal build is offline. This maintenance tool reads the source archive
used by the benchmark controls, without running any scripts from the archive.
"""

import argparse
import hashlib
import tarfile
from pathlib import Path, PurePosixPath

ROOT = Path(__file__).resolve().parents[2]
DEST = ROOT / "third_party/libwebp"
RELEASE = "libwebp-1.6.0"
ARCHIVE = f"https://storage.googleapis.com/downloads.webmproject.org/releases/webp/{RELEASE}.tar.gz"
SHA256 = "e4ab7009bf0629fd11982d4c2aa83964cf244cffba7347ecd39019a9e38c4564"


def selected(path):
    if str(path) in ("AUTHORS", "COPYING", "PATENTS"):
        return True
    if str(path.parent) not in (
        "sharpyuv",
        "src/dec",
        "src/dsp",
        "src/enc",
        "src/utils",
        "src/webp",
    ):
        return False
    if path.suffix not in (".c", ".h") or path.name in (
        "mux.h",
        "demux.h",
        "idec_dec.c",
        "picture_psnr_enc.c",
    ):
        return False
    return not any(x in path.stem for x in ("mips", "msa", "riscv"))


def main():
    parser = argparse.ArgumentParser(description=__doc__, epilog=ARCHIVE)
    parser.add_argument("--archive", type=Path, default=ROOT / ".cache/libwebp.tar.gz")
    parser.add_argument("--write", action="store_true", help="replace tracked files")
    args = parser.parse_args()
    if hashlib.sha256(args.archive.read_bytes()).hexdigest() != SHA256:
        parser.error(f"Expected {ARCHIVE}")
    checked = set()
    with tarfile.open(args.archive) as source:
        for member in source:
            path = PurePosixPath(member.name).relative_to(RELEASE)
            if not member.isfile() or not selected(path):
                continue
            data = source.extractfile(member).read()
            dest = DEST / path
            if args.write:
                dest.parent.mkdir(parents=True, exist_ok=True)
                dest.write_bytes(data)
            if not dest.is_file() or dest.read_bytes() != data:
                raise ValueError(f"{path} differs from {RELEASE}")
            checked.add(dest)
    extras = {p for p in DEST.rglob("*") if p.is_file()} - checked
    if extras:
        raise ValueError(f"Unverified files under {DEST}: {sorted(extras)}")
    print(f"Verified {len(checked)} files from {RELEASE}")


if __name__ == "__main__":
    main()
