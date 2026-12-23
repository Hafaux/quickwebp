"""Recompute sprite comparisons from all timed repetitions and their pixel checks."""

import argparse
import csv
import hashlib
import json
from pathlib import Path
from statistics import median

from sprite_report import duration, read, sprite_groups


def ratio(methods, own, other):
    ours, theirs = methods[own], methods[other]
    pairs = [
        median(y) / median(x)
        for x, y in zip(ours["passes"], theirs["passes"], strict=True)
    ]
    return dict(
        other=other,
        ratio=theirs["ms"] / ours["ms"],
        pass_ratios=pairs,
        passes_faster=sum(x > 1 for x in pairs),
    )


def all_methods(data, rounds, unit="ms"):
    result = {}
    for k, row in data.items():
        check = (
            row
            if unit == "ms"
            else dict(
                row,
                ms=row["us"] * 0.001,
                passes=[[x * 0.001 for x in s] for s in row["passes"]],
            )
        )
        if unit == "us":
            # Use the original measurement units before any unit conversion.
            duration(dict(row, ms=row["us"]), rounds)
        else:
            duration(row, rounds)
        if not isinstance(row["loops"], int) or row["loops"] < 1:
            raise ValueError(f"Bad sample count for {k}")
        result[k] = check
    return result


def compare(rows, checks, rounds):
    times = all_methods(rows, rounds)
    own = "QuickSprites"
    ranked = sorted(times, key=lambda name: times[name]["ms"])
    if times.keys() != checks.keys() or own not in times:
        raise ValueError("Missing controls")
    for k in ranked:
        if k.startswith(own) and checks[k]["pixels"]:
            raise ValueError(f"Unexpected RGBA change in {k}")
    controls = [k for k in ranked if not k.startswith(own)]
    if not controls:
        raise ValueError("Missing external measurements")
    exact = [k for k in controls if not checks[k]["pixels"]]
    independent = [k for k in exact if "QuickWebP" not in k]
    best = controls[0]
    return dict(
        ms=times[own]["ms"],
        render_ms=times[own + " render"]["ms"],
        fresh_ms=times[own + " fresh"]["ms"],
        one_ms=times[own + " 1"]["ms"],
        bytes=checks[own]["bytes"],
        exact_alternatives=len(exact),
        timed_alternatives=len(controls),
        fastest=ratio(times, own, best),
        changed_pixels=checks[best]["pixels"],
        visible_changes=checks[best]["visible_pixels"],
        max_error=checks[best]["max_error"],
        fastest_exact=ratio(times, own, exact[0]) if exact else None,
        independent_exact=ratio(times, own, independent[0]) if independent else None,
    )


def thread_cpu(path):
    """Check all raw counter readings, separately from elapsed-time trials."""
    grid = {}
    kinds = ("copy", "turn", "over", "layers", "single")
    sizes = (8, 16, 17, 24, 32, 48, 63, 64, 96, 128, 256, 512)
    with path.open(newline="") as f:
        for row in csv.DictReader(f):
            k, w = row["kind"], int(row["side"])
            across = max(2, (256 if w < 32 else 512) // w)
            n = 1 if k == "single" else across**2
            changed = int(row["differing_apple_pixels"])
            if (
                k not in kinds
                or w not in sizes
                or int(row["count"]) != n
                or changed < 0
                or changed > n * w * w
                or (k not in ("over", "layers") and changed)
            ):
                raise ValueError(f"Bad CPU case {k} {w}")
            samples = grid.setdefault((k, w), dict(n=n, changed=changed, times={}))
            key = int(row["pass"]), int(row["round"])
            if key in samples["times"] or changed != samples["changed"]:
                raise ValueError(
                    "Repeated sample or changing output in CPU measurements"
                )
            loops = int(row["loops"])
            if loops != 1 + 720000 // (n * w * w):
                raise ValueError("Unexpected CPU loop count")
            names = ["quick", "vimage"]
            if k == "copy":
                names.append("memcpy")
            elif row["memcpy_cpu_ns"]:
                raise ValueError("Unexpected row-copy measurement")
            times = {m: int(row[m + "_cpu_ns"]) / loops for m in names}
            if min(times.values()) <= 0:
                raise ValueError("Bad CPU counter")
            samples["times"][key] = times
    result = []
    for w in sizes:
        for k in kinds:
            trial = grid[k, w]
            times = trial["times"]
            if len(times) != 21:
                raise ValueError("Missing CPU time measurements")
            passes = {
                m: [median(times[p, r][m] for r in range(1, 8)) for p in (1, 2, 3)]
                for m in times[1, 1]
            }
            result.append(
                dict(
                    kind=k,
                    side=w,
                    n=trial["n"],
                    vimage_different_pixels=trial["changed"],
                    pass_ns=passes,
                    cpu_ns={m: median(values) for m, values in passes.items()},
                )
            )
    return result


def summarize(folder):
    # Also validates three matched sizes, methods and source identities.
    sprite_groups(folder)
    accuracy = read(folder / "accuracy.json")
    if (
        accuracy["alpha_pairs"] != 65536
        or accuracy["buffer_alignment"] != 216
        or not accuracy["accelerated"]
        or accuracy["trim_bounds"] != 2000
        or accuracy["named_placements"] != 24
        or accuracy["named_placements"] != accuracy["fallback_placements"]
        or accuracy["frame_transforms"] != 2304
        or accuracy["fallback_frame_transforms"] != 128
        or accuracy["patches"] != accuracy["fallback_patches"]
        or accuracy["bound_draws"] != accuracy["fallback_bound_draws"]
        or accuracy["exports"] != 32
        or accuracy["fallback_exports"] != accuracy["exports"]
        or accuracy["staged_layers"] != 2063
        or accuracy["zero_base"] != 96
        or not accuracy["direct_binding"]
    ):
        raise ValueError("Missing complete accuracy results")
    files = {}
    hashes = {}

    def recorded(name, key):
        path = folder / name
        files[name] = hashlib.sha256(path.read_bytes()).hexdigest()
        doc = read(path)
        for k, v in doc[key].items():
            if hashes.setdefault(k, v) != v:
                raise ValueError(f"Different {k} in {name}")
        return doc

    atlas = recorded("atlas.json", "sources")
    result = dict(
        python=atlas["python"],
        platform=atlas["platform"],
        accuracy=accuracy,
        files=files,
        hashes=hashes,
        atlas=[],
        draw=[],
        transform=[],
        packing=[],
    )
    cpu_file = folder / "thread-cpu.csv"
    if cpu_file.exists():
        files[cpu_file.name] = hashlib.sha256(cpu_file.read_bytes()).hexdigest()
        result["thread_cpu"] = thread_cpu(cpu_file)
    for r in atlas["cases"]:
        methods = all_methods(r["times"], atlas["rounds"])
        times = {k: m["ms"] for k, m in methods.items()}
        own = "QuickSprites complete"
        controls = [k for k in methods if k.endswith("fixed layout")]
        fastest = min(controls, key=times.get)
        independent = min((k for k in controls if "QuickWebP" not in k), key=times.get)
        hybrid = min((k for k in controls if "QuickWebP" in k), key=times.get)
        result["atlas"].append(
            dict(
                frames=r["frames"],
                sheet=r["sheet"],
                turns=r["rotated"],
                occupancy=r["padded_occupancy"],
                ms=times,
                quickest=ratio(methods, own, fastest),
                independent_exact=ratio(methods, own, independent),
                same_codec_reused=ratio(methods, "QuickSprites reused", hybrid),
                json_export=ratio(methods, own, "QuickSprites Python JSON"),
                pillow=ratio(methods, own, "Pillow fixed layout"),
                patch=ratio(methods, "patch one raw", "Pillow patch one raw"),
                update_vs_full=ratio(methods, "patch one raw", "reuse raw layout"),
                draw_vs_extract=ratio(
                    methods, "angled fresh names", "angled fresh extracts"
                ),
                draw_vs_upright=ratio(
                    methods, "angled reused names", "angled separate sources"
                ),
                sampled_bytes=r["angled_map_bytes"],
                output_bytes={k: methods[k]["bytes"] for k in [own, *controls]},
            )
        )
    references = {}
    for side in (16, 64, 256):
        run = recorded(f"sprites-{side}.json", "source_hash")
        for r in run["results"]:
            if r["kind"].startswith("webp") and not r.get("webp_input_hash"):
                raise ValueError("Missing compressed input digest")
            references[side, r["kind"]] = r["rgba"], r.get("webp_input_hash")
            result["draw"].append(
                dict(
                    kind=r["kind"],
                    side=side,
                    n=r["across"] ** 2,
                    pixels=r["pixels"],
                    **compare(r["timings"], r["checks"], run["rounds"]),
                )
            )
    for label, count in (("turns", 15), ("allsimd", 18)):
        if not (folder / f"{label}.json").exists():
            continue
        extra = recorded(f"{label}.json", "files")
        if len(extra["results"]) != count:
            raise ValueError(f"Incomplete {label} controls")
        result[label] = []
        for r in extra["results"]:
            if label == "allsimd" and references[r["side"], r["kind"]] != (
                r["rgba"],
                r.get("webp_input_hash"),
            ):
                raise ValueError("The Pillow builds received different pixels")
            result[label].append(
                dict(
                    kind=r["kind"],
                    side=r["side"],
                    n=r["across"] ** 2,
                    **compare(r["timings"], r["checks"], extra["rounds"]),
                )
            )
    t = recorded("transform.json", "hashes")
    if len(t["cases"]) != 12:
        raise ValueError("Incomplete transform grid")
    for r in t["cases"]:
        rows = r["methods"]
        if not r["angle"] and (
            "libyuv" not in rows
            or (
                "turns" in result
                and not {"fast_image_resize serial", "fast_image_resize parallel"}
                <= rows.keys()
            )
        ):
            raise ValueError("Missing native resize controls")
        summary = compare(rows, {k: v["check"] for k, v in rows.items()}, t["rounds"])
        if r["angle"]:
            summary["map"] = ratio(rows, "QuickSprites", "QuickSprites no map")
        result["transform"].append(
            dict(
                source=r["input"],
                size=r["output"],
                angle=r["angle"],
                filter=r["mode"],
                **summary,
            )
        )
    p = recorded("pack.json", "hashes")
    if len(p["records"]) != 24:
        raise ValueError("Incomplete packing grid")
    for r in p["records"]:
        methods = all_methods(r["methods"], p["rounds"], "us")
        for m in methods.values():
            if not (
                0 < m["occupancy"] <= 1 and m["pixels"] == m["width"] * m["height"]
            ):
                raise ValueError("Invalid reported area")
        controls = [k for k in methods if not k.startswith("QuickSprites")]
        best = min(controls, key=lambda k: methods[k]["us"])
        own = "QuickSprites fast"
        our = methods[own]
        result["packing"].append(
            dict(
                kind=r["kind"],
                count=r["count"],
                rotate=r["rotate"],
                us=our["us"],
                occupancy=our["occupancy"],
                fastest=ratio(methods, own, best),
                fastest_occupancy=methods[best]["occupancy"],
                area_ratio=our["pixels"] / methods[best]["pixels"],
                smallest_area_ratio=our["pixels"]
                / min(methods[k]["pixels"] for k in controls),
            )
        )
    return result


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("folder", type=Path)
    cli.add_argument("--out", type=Path)
    args = cli.parse_args()
    data = summarize(args.folder)
    if args.out:
        args.out.write_text(json.dumps(data, indent=2) + "\n")
    for r in data["atlas"]:
        print(
            "atlas",
            r["frames"],
            round(r["ms"]["QuickSprites complete"], 4),
            r["quickest"]["other"],
            round(r["quickest"]["ratio"], 3),
        )
    for r in data["draw"]:
        v = r["fastest_exact"]
        print(
            "draw",
            r["side"],
            r["kind"],
            round(r["ms"], 4),
            v["other"] if v else "no exact match",
            round(v["ratio"], 3) if v else "-",
            r["fastest"]["other"],
            round(r["fastest"]["ratio"], 3),
            r["changed_pixels"],
        )
    for key in ("draw", "transform", "packing", "turns", "allsimd"):
        if key not in data:
            continue
        rows = data[key]
        wins = sum(r["fastest"]["ratio"] > 1 for r in rows)
        print(
            key,
            "faster than the lowest time, including different results",
            wins,
            "of",
            len(rows),
        )
