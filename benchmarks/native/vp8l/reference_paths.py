"""Feed matching raw pixels and external WebPs to the instrumented decoder."""

from pathlib import Path

import group_cases
import memory
import transform_cases
from corpus import bench, fixtures, sources
from noise import noise


def manifest(output):
    folder = output.parent / "sanitizer-inputs"
    folder.mkdir(exist_ok=True, parents=True)
    records = []
    encoders = {
        kind: bench.Codec(bench.tuned, mode, 1)
        for kind, mode in bench.QUICK_MODES.items()
    }
    for group, r, base in fixtures():
        w, h = r["w"], r["h"]
        rgba = base.with_suffix(".rgba")
        for src in sources:
            records.append((w, h, rgba, base.with_suffix("." + src)))
        image = w, h, rgba.read_bytes()
        for kind, encoder in encoders.items():
            path = folder / f"{group}-{r['id']}-{kind}.webp"
            path.write_bytes(encoder.encode(image, True))
            records.append((w, h, rgba, path))
    if len(records) != 64 * 7:
        raise ValueError("Incomplete development corpus")
    memory.prepare()
    for kind in ["fast", "z6"]:
        records.append(
            (memory.w, memory.h, memory.folder / "rgba", memory.folder / kind)
        )
    for ch in [1, 3, 4]:
        w, h = 1537, 413
        raw = bytes(noise(9142 + ch, w, h, ch, 253))
        path = folder / f"noise{ch}.webp"
        pixels = path.with_suffix(".rgba")
        pixels.write_bytes(raw)
        path.write_bytes(encoders["compact"].encode((w, h, raw), True))
        records.append((w, h, pixels, path))
    _, combinations = transform_cases.check(bench.tuned, folder / "transforms")
    if len(combinations) != 268:
        raise ValueError("Incomplete transform and predictor coverage")
    records.extend(combinations)
    _, groups = group_cases.check(bench.tuned, folder / "groups")
    if len(groups) != 21:
        raise ValueError("Incomplete prefix group coverage")
    records.extend(groups)
    with output.open("w") as file:
        for w, h, pixels, path in records:
            a, b = (
                pixels.relative_to(Path.cwd()) if pixels.is_absolute() else pixels,
                path.relative_to(Path.cwd()) if path.is_absolute() else path,
            )
            print(w, h, a, b, file=file)


if __name__ == "__main__":
    manifest(Path(".work/reference-streams.txt"))
