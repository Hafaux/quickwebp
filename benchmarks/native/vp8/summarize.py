"""Summarize complete VP8 runs using only the Python standard library."""

import argparse
import gzip
import json
import math
from pathlib import Path
from statistics import median

OFFICIAL = {"lossy", "simplelf-lossy", "a_lossy"}


def read(path):
    with gzip.open(path, "rt") as src:
        head, *rows, tail = map(json.loads, src)
    sizes = sum(r["w"] * r["h"] for r in rows)
    data = {r["name"]: r for r in rows}
    if not (
        tail["count"] == len(rows) == len(data) and tail["pixels"] == sizes and rows
    ):
        raise ValueError(f"{path} has incomplete or duplicated results")
    return head["meta"], data, tail


def load(paths):
    records = [read(p) for p in paths]
    meta, first, tail = records[0]
    if len(set(r[0]["seed"] for r in records)) != len(records):
        raise ValueError("Repeated seeds")
    for info, data, end in records:
        if (
            any(info[k] != meta[k] for k in info if k not in ("seed", "utc"))
            or end != tail
            or first.keys() != data.keys()
        ):
            raise ValueError("Different protocols, builds or input sets")
        for name, r in data.items():
            f = first[name]
            if (
                any(r[k] != f[k] for k in ("w", "h", "input", "alpha"))
                or r["decode"].keys() != f["decode"].keys()
            ):
                raise ValueError((name, "input changed"))
            for k, entry in r["decode"].items():
                e = f["decode"][k]
                if (entry["sha"], entry["rgba"]) != (e["sha"], e["rgba"]) or entry[
                    "times"
                ].keys() != e["times"].keys():
                    raise ValueError(
                        (name, k, "decoder inputs or reference pixels changed")
                    )
                if any(key.startswith("Quick") for key in entry["different"]):
                    raise ValueError((name, k, "incorrect QuickWebP decode"))
            if "encode" in r:
                e = r["encode"]
                if e.keys() != f["encode"].keys() or any(
                    e[k]["sha"] != f["encode"]["Quick"]["sha"]
                    or e[k]["rgba"] != e["Google1"]["rgba"]
                    for k in ("Quick", "Quick1")
                ):
                    raise ValueError((name, "encoder accuracy or determinism"))
    return meta, [record[1] for record in records], tail


def pool(first, which):
    if which == "all":
        return list(first)
    if which == "official":
        if not OFFICIAL.issubset(first):
            raise ValueError("The official subset requires the WPD suite")
        return sorted(OFFICIAL)

    def accept(r):
        return {
            "opaque": r["alpha"] is False,
            "alpha": r["alpha"] is True,
            "photos": r["name"].startswith("photo_"),
            "tiny": r["w"] * r["h"] <= 65536,
            "large": r["w"] * r["h"] > 1048576,
        }[which]

    return [k for k, r in first.items() if accept(r)]


def timing(r, kind):
    return r["encode"] if kind == "encode" else r["decode"][kind]["times"]


def reference(player):
    """Match the worker settings in controls.encoders and controls.decoders."""
    if player.startswith("Quick"):
        return player
    if player in ("Head1", "Google1", "Go1"):
        return "Quick1"
    if player.startswith("WPD"):
        return "Quick" + player[3:]
    if player.startswith("Head") or player in ("Google", "Go"):
        return "Quick"
    return None


def summarize(runs, kind, names):
    if not names:
        raise ValueError("No matching inputs")
    first = runs[0]
    players = timing(first[names[0]], kind)
    npx = sum(first[s]["w"] * first[s]["h"] for s in names)
    elapsed = {}
    identical = {}
    table = {}
    for player in players:
        # Give each independent run equal weight, even for small files
        # that were repeated inside the timer to improve resolution.
        samples = [
            [median(timing(r[s], kind)[player]["ms"]) for s in names] for r in runs
        ]
        elapsed[player] = ms = [median(v) for v in zip(*samples)]
        f = table[player] = dict(
            ms=sum(ms),
            passes_ms=list(map(sum, samples)),
            mp_s=npx / (1000 * sum(ms)),
            median_image_ms=median(ms),
            p95_image_ms=sorted(ms)[math.ceil(len(ms) * 0.95) - 1],
        )
        if kind == "encode":
            data = [first[s]["encode"][player] for s in names]
            error = sum(d["sse"] for d in data)
            identical[player] = [
                all(
                    run[s]["encode"][player]["rgba"]
                    == run[s]["encode"]["Google1"]["rgba"]
                    for run in runs
                )
                for s in names
            ]
            size = sum(d["bytes"] for d in data)
            f.update(
                bytes=size,
                bits_per_pixel=8 * size / npx,
                psnr=10 * math.log10(3 * 255**2 * npx / error) if error else None,
                ssim=sum(
                    d["ssim"] * first[s]["w"] * first[s]["h"]
                    for s, d in zip(names, data)
                )
                / npx,
                changed_files=sum(
                    any(run[s]["encode"][player]["sha"] != d["sha"] for run in runs)
                    for s, d in zip(names, data)
                ),
            )
        else:
            identical[player] = [
                all(player not in run[s]["decode"][kind]["different"] for run in runs)
                for s in names
            ]
        f["different"] = identical[player].count(False)
    # Unknown thread budgets retain raw times, never a speed ratio. A
    # fixed worker count is not interchangeable with automatic scheduling.
    matched = {}
    for name, item in table.items():
        ref = reference(name)
        if ref not in elapsed:
            continue
        if not name.startswith("Quick"):
            matched.setdefault(ref, []).append(name)
        if item["different"]:
            continue
        item.update(
            reference=ref,
            speedup=item["ms"] / table[ref]["ms"],
            quick_wins=sum(a < b for a, b in zip(elapsed[ref], elapsed[name])),
            ties=sum(a == b for a, b in zip(elapsed[ref], elapsed[name])),
        )
    result = dict(count=len(names), pixels=npx, players=table)
    for ref, key in (("Quick1", "single_worker"), ("Quick", "matching")):
        controls = matched.get(ref, [])
        eligible = [k for k in controls if not table[k]["different"]]
        if not eligible:
            continue
        fastest = min(eligible, key=lambda k: table[k]["ms"])
        # Pick only a control that produced correct pixels for this input
        # on every pass, including when choosing the best per image.
        best = [
            min(elapsed[k][i] for k in controls if identical[k][i])
            for i in range(len(names))
        ]
        quick = elapsed[ref]
        result[key] = dict(
            controls=eligible,
            fastest=fastest,
            speedup=table[fastest]["speedup"],
            wins=table[fastest]["quick_wins"],
            per_image_ms=sum(best),
            per_image_speedup=sum(best) / sum(quick),
            per_image_wins=sum(a < b for a, b in zip(quick, best)),
            per_image_ties=sum(a == b for a, b in zip(quick, best)),
        )
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("paths", type=Path, nargs="+")
    parser.add_argument(
        "--subset",
        default="all",
        choices=("all", "opaque", "alpha", "photos", "tiny", "large", "official"),
    )
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    meta, runs, tail = load(args.paths)
    names = pool(runs[0], args.subset)
    kinds = list(meta["sources"])
    if "encode" in next(iter(runs[0].values())):
        kinds.insert(0, "encode")
    results = {kind: summarize(runs, kind, names) for kind in kinds}
    if args.json:
        print(json.dumps(results, indent=2))
        return
    print(
        meta["suite"],
        meta["group"],
        len(names),
        "images",
        len(runs),
        "passes",
        tail["skipped"],
        "non-opaque inputs skipped",
    )
    for kind, r in results.items():
        tab = r["players"]
        print(
            kind,
            "ms",
            "MP/s",
            "vs Quick",
            "speedup",
            "Quick wins",
            "different RGBA",
            "bytes PSNR SSIM" if kind == "encode" else "",
        )
        for k, d in sorted(tab.items(), key=lambda item: item[1]["ms"]):
            s = f"{k:16} {d['ms']:10.3f} {d['mp_s']:7.1f}"
            if "reference" in d:
                s += f" {d['reference']:8} {d['speedup']:6.3f} {d['quick_wins']:6d}"
            else:
                s += f" {'-':8} {'-':>6} {'-':>6}"
            s += f" {d['different']:6d}"
            if kind == "encode":
                s += f" {d['bytes']:12d} {d['psnr'] or math.inf:6.2f} {d['ssim']:.6f}"
                if d["changed_files"]:
                    s += f" ({d['changed_files']} files vary)"
            print(s)
        for key, label in (("single_worker", "One worker"), ("matching", "Auto")):
            if key in r:
                best = r[key]
                print(
                    f"{label} · fastest pixel match {best['fastest']}, "
                    f"QuickWebP won {best['wins']}/{len(names)}"
                )


if __name__ == "__main__":
    main()
