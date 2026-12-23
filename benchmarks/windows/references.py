"""Write the cross-platform reference manifest from the Apple Silicon check build."""

import argparse
import ctypes
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "native"))
from corpus import bench, fixtures
from native_timer import decode_ms


def emit(dest):
    dest.mkdir(exist_ok=True, parents=True)
    quick = bench.Codec(bench.tuned, 0, 1)
    compact = bench.Codec(bench.tuned, 1, 1)
    reference = bench.Codec(bench.stock, 1, 1)
    lines = []
    for group, r, src in fixtures():
        fast = dest / (group + "-" + r["id"] + ".fast")
        pixels = src.with_suffix(".rgba")
        image = r["w"], r["h"], pixels.read_bytes()
        fast.write_bytes(quick.encode(image, True))
        encoded = compact.encode(image, True)
        path = dest / (group + "-" + r["id"] + ".compact")
        for data in (fast.read_bytes(), encoded):
            out = ctypes.create_string_buffer(len(image[2]))
            decode_ms(reference, image, data, out, 1)
        path.write_bytes(encoded)
        # Relative to the Windows test directory containing .work/corpus and reference/.
        lines.append(
            " ".join(
                (
                    str(r["w"]),
                    str(r["h"]),
                    pixels.relative_to(Path.cwd()).as_posix(),
                    "reference/" + fast.name,
                    "reference/" + path.name,
                )
            )
        )
    if len(lines) != 64:
        raise ValueError("Missing or extra development images")
    (dest / "manifest.txt").write_text("\n".join(lines) + "\n")
    print("Verified", len(lines), "sets of Windows interchange files")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--dest", type=Path, default=Path(".work/windows/reference"))
    emit(p.parse_args().dest)
