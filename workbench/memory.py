"""Run each configuration in a fresh process. Peak RSS on Darwin is bytes."""

import ctypes as C
import json
import resource
import subprocess
import sys
import time
from pathlib import Path

from corpus import bench
from implementations import codec
from results_dir import artifact

folder = Path(".work/resources")
w, h = 3840, 2160


def prepare():
    folder.mkdir(exist_ok=True, parents=True)
    tw, th, raw = bench.read(".cache/kodak/kodim01.png")
    assert tw == 768 and th == 512
    raw = b"".join(raw[4 * tw * (y % th) : 4 * tw * (y % th + 1)] * 5 for y in range(h))
    (folder / "rgba").write_bytes(raw)
    for kind, name in [("fast", "WLL Fast"), ("z6", "libwebp z6")]:
        (folder / kind).write_bytes(codec(name, True).encode((w, h, raw), True))


def usage():
    r = resource.getrusage(resource.RUSAGE_SELF)
    return r.ru_maxrss, r.ru_utime + r.ru_stime, time.perf_counter_ns()


def run_one(key, source):
    encode = source == "encode"
    c = codec(key, encode)
    if encode:
        img = (w, h, (folder / "rgba").read_bytes())

        def call():
            return c.encode(img)
    else:
        data = (folder / source).read_bytes()
        img = (w, h, None)
        out = C.create_string_buffer(4 * w * h)
        C.memset(out, 0xA5, len(out))

        def call():
            return c.decode(img, data, out)

    before = usage()
    expected = call()
    warm = usage()
    count = 7
    for _ in range(count):
        if call() != expected:
            raise ValueError(f"{key} returned inconsistent results")
    end = usage()
    if encode:
        payload = c.encode(img, True)
        assert len(payload) == expected
        out = C.create_string_buffer(4 * w * h)
        codec("libwebp", False).decode(img, payload, out)
        assert out.raw == img[2]
    else:
        assert out.raw == (folder / "rgba").read_bytes()
    item = dict(
        source=source,
        name=key,
        rounds=count,
        baseline=before[0],
        peak=end[0],
        extra=end[0] - before[0],
        cold_ms=(warm[2] - before[2]) / 1e6,
        wall_ms=(end[2] - warm[2]) / (count * 1e6),
        cpu_ms=(end[1] - warm[1]) * 1e3 / count,
    )
    print(json.dumps(item))


def collect():
    prepare()
    results = []
    for src in ("encode", "fast", "z6"):
        names = (
            [
                "WLL Fast",
                "Previous",
                "Fast 1",
                "Fast 2",
                "Fast auto",
                "Compact 1",
                "Compact 2",
                "Compact auto",
                "libwebp z0",
                "libwebp z0 MT",
                "libwebp z6",
                "zenwebp",
                "image-webp",
            ]
            if src == "encode"
            else [
                "WPD 1",
                "WPD 2",
                "WPD auto",
                "ImageIO",
                "zenwebp",
                "image-webp",
                "WLL",
                "libwebp",
                "Previous",
                "Quick 1",
                "Quick 2",
                "Quick auto",
            ]
        )
        for name in names:
            r = json.loads(
                subprocess.check_output([sys.executable, __file__, name, src])
            )
            results.append(r)
            print(
                f"{src} {name:16} {r['extra'] / 2**20:6.1f} MiB   {r['wall_ms']:6.1f} ms  {r['cpu_ms']:6.1f} cpu ms",
                flush=True,
            )
    report = dict(
        source="kodim01 tiled to 3840x2160",
        unit="peak resident bytes per fresh process; baseline includes caller buffers",
        rows=results,
    )
    artifact("resources.json").write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    if len(sys.argv) == 3:
        run_one(*sys.argv[1:])
    else:
        collect()
