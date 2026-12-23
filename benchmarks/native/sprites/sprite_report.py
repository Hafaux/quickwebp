"""Render a standalone report from verified sprite timings."""

import argparse
import hashlib
import json
import math
from pathlib import Path
from statistics import median

KINDS = {
    "turn": (
        "Turn",
        "quarter turns",
        "Mixed right-angle turns with all four RGBA channels preserved.",
    ),
    "layers": (
        "Blend",
        "overlapping layers",
        "Turn sprites and blend them in order on a transparent sheet.",
    ),
    "webp": (
        "WebP sheet",
        "a sheet of WebPs",
        "Open lossless WebPs, turn and place each frame, then save the sheet.",
    ),
    "webp_layers": (
        "WebP blend",
        "blending WebPs",
        "Decode, turn, overlap and blend sprites, then save a lossless WebP.",
    ),
    "copy": (
        "Copy",
        "plain placement",
        "Write every pixel, including RGB under zero alpha.",
    ),
    "over": (
        "Over",
        "transparency",
        "Composite nonoverlapping sprites over a transparent background.",
    ),
}


def read(path):
    return json.loads(path.read_text(encoding="utf-8"))


def duration(row, rounds):
    passes = row["passes"]
    if len(passes) != 3 or any(len(v) != rounds for v in passes):
        raise ValueError("A complete measurement needs three passes")
    if any(not (0 < x < math.inf) for p in passes for x in p):
        raise ValueError("Unexpected time")
    ms = median(median(p) for p in passes)
    if ms != row["ms"]:
        raise ValueError("Inconsistent measurement summary")
    return ms


def short(label):
    for suffix in (" 12", " 8", " 4", " 1"):
        if label.endswith(suffix):
            return label[: -len(suffix)] + " · " + suffix.strip()
    return label


def draws(row, rounds):
    own = "QuickSprites"
    rows = row["timings"]
    checks = row["checks"]
    if rows.keys() != checks.keys() or own not in rows:
        raise ValueError("Missing checks")
    times = {key: duration(value, rounds) for key, value in rows.items()}
    ranked = sorted(times, key=times.get)
    external = [key for key in ranked if not key.startswith(own)]
    if not external or any(
        checks[key]["pixels"] for key in rows if key.startswith(own)
    ):
        raise ValueError("Missing alternative or unexpected result")
    exact = [key for key in external if not checks[key]["pixels"]]
    fastest = external[0]
    rival = exact[0] if exact else fastest
    show = list(dict.fromkeys([own, rival, fastest, own + " 1", own + " fresh"]))
    if fastest == rival and "Pillow" in external and len(show) < 5:
        show.append("Pillow")
    bars = [
        dict(name=short(key), time=times[key], changed=bool(checks[key]["pixels"]))
        for key in show
    ]
    kind = row["kind"]
    n = row["across"] ** 2
    side = row["side"]
    _, task, detail = KINDS[kind]
    note = "Times include the draw call on a saved layout. Fresh includes setup."
    if not exact:
        note = (
            "* Every other method changed some pixels. This compares elapsed time only."
        )
    elif fastest != rival:
        note = "* Some pixels differ. The ratio uses the fastest match for all four channels."
    elif any(b["changed"] for b in bars):
        note = (
            "* Some pixels differ. Both methods in the ratio matched all four channels."
        )
    return dict(
        label=f"{n:,} sprites · {side} × {side}",
        task=task,
        detail=detail,
        note=note,
        bars=bars,
    )


def workflow(row, rounds, reuse=False):
    times = {key: duration(v, rounds) for key, v in row["times"].items()}
    controls = sorted([k for k in times if k.endswith("fixed layout")], key=times.get)
    if len(controls) != 31:
        raise ValueError("Incomplete fixed-layout controls")
    same = [k for k in controls if "QuickWebP" in k]
    independent = [k for k in controls if "QuickWebP" not in k]
    if reuse:
        keys = [
            "QuickSprites reused",
            same[0],
            "QuickSprites complete",
            next(
                k for k in same if ("libyuv" if "vImage" in same[0] else "vImage") in k
            ),
            "QuickWebP + OpenCV fixed layout",
        ]
        note = (
            "Reused and the alternatives start with known placements and JSON. "
            "Complete also finds the layout and writes the map. All use QuickWebP."
        )
    else:
        keys = [
            "QuickSprites complete",
            independent[0],
            "QuickSprites Python JSON",
            "Pillow fixed layout",
        ]
        note = (
            "All pixels and maps match. The ratio uses the fastest independent pipeline. "
            "Each alternative gets the finished layout and JSON for free."
        )
    w, h = row["sheet"]
    return dict(
        label=f"{row['frames']:,} varied sprites · {w} × {h} sheet",
        task="a saved layout" if reuse else "a complete atlas",
        detail=f"Open WebPs, turn {row['rotated']:,} sprites, extend borders and return a WebP and a JSON map.",
        note=note,
        bars=[
            dict(
                name=short(k.removesuffix(" fixed layout")),
                time=times[k],
            )
            for k in keys
        ],
    )


def sprite_groups(folder):
    expected = {(16, 32), (64, 16), (256, 4)}
    atlas = read(folder / "atlas.json")
    cases = sorted(atlas["cases"], key=lambda x: x["side"])
    if {(r["side"], r["across"]) for r in cases} != expected or len(cases) != len(
        expected
    ):
        raise ValueError("Incomplete atlas set")
    result = [
        dict(
            title="Atlas", index=1, cases=[workflow(r, atlas["rounds"]) for r in cases]
        ),
        dict(
            title="Reuse",
            index=1,
            cases=[workflow(r, atlas["rounds"], True) for r in cases],
        ),
    ]
    selected = {k: [] for k in KINDS}
    for side, across in sorted(expected):
        run = read(folder / f"sprites-{side}.json")
        for key in (
            "quicksprites.py",
            "quicksprites.dylib",
            "tuned.dylib",
            "_qs_collect.abi3.so",
            "sprite_bench.py",
            "controls.dylib",
            "stock.dylib",
        ):
            if run["source_hash"].get(key) != atlas["sources"].get(key) or not atlas[
                "sources"
            ].get(key):
                raise ValueError(f"Inconsistent source or buffer collector in {key}")
        if (
            len(run["results"]) != len(KINDS)
            or {r["kind"] for r in run["results"]} != KINDS.keys()
        ):
            raise ValueError("Incomplete sprite set")
        for r in run["results"]:
            if (r["side"], r["across"]) != (side, across):
                raise ValueError("Unmatched sheet")
            selected[r["kind"]].append(draws(r, run["rounds"]))
    for key, cases in selected.items():
        result.append(dict(title=KINDS[key][0], index=1, cases=cases))
    return result


def build(folder, out):
    data = {
        "platform": read(folder / "atlas.json")["platform"],
        "groups": sprite_groups(folder),
    }
    payload = json.dumps(
        data, ensure_ascii=False, separators=(",", ":"), allow_nan=False
    )
    template = Path(__file__).with_name("results.html").read_text(encoding="utf-8")
    page = template.replace("/*DATA*/null", payload.replace("<", r"\u003c"))
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(page, encoding="utf-8")
    print(hashlib.sha256(page.encode()).hexdigest(), out)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--results", type=Path, required=True)
    cli.add_argument("--out", type=Path, required=True)
    args = cli.parse_args()
    build(args.results, args.out)
