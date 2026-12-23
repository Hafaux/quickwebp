"""Fetch only the 29 public PNGs for the 0.4 wheel benchmark, or verify a cache."""

from __future__ import annotations

import argparse
import hashlib
import tempfile
import urllib.request
from pathlib import Path

PINS = Path(__file__).resolve().parents[1] / "pins/inputs.sha256"


def photos():
    hashes = dict(
        line.split(None, 1)[::-1] for line in PINS.read_text().splitlines() if line
    )
    for i in range(1, 25):
        name = f"kodim{i:02}.png"
        yield (
            f"kodak/{name}",
            f"https://r0k.us/graphics/kodak/kodak/{name}",
            hashes[f"kodak/{name}"],
        )
    for i in range(1, 6):
        name = f"alpha{i}.png"
        yield name, f"https://www.gstatic.com/webp/gallery3/{i}.png", hashes[name]


def prepare(root: Path, verify_only: bool) -> None:
    for name, url, expected in photos():
        path = root / name
        if not path.is_file():
            if verify_only:
                raise FileNotFoundError(path)
            print(f"Getting {name}", flush=True)
            path.parent.mkdir(exist_ok=True, parents=True)
            with tempfile.TemporaryDirectory(dir=path.parent) as tmp:
                candidate = Path(tmp) / "download"
                with urllib.request.urlopen(url, timeout=60) as response:
                    candidate.write_bytes(response.read(16 << 20))
                if hashlib.sha256(candidate.read_bytes()).hexdigest() != expected:
                    raise ValueError(f"Unexpected download for {name}")
                candidate.rename(path)
        if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
            raise ValueError(f"Checksum mismatch for {path}")
    print("Verified 24 Kodak and 5 WebP gallery PNGs.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument(
        "--verify-only", action="store_true", help="Never download missing files"
    )
    args = parser.parse_args()
    prepare(args.directory, args.verify_only)
