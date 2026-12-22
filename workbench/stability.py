"""Quantify per-file consistency and sensitivity to the mix of original images.

The resampling unit is an original, including every encoding of that original.
Within a collection the same number of originals are drawn with replacement.
This describes this corpus. It does not estimate cross-machine uncertainty.
"""

import argparse
import json
import random
from collections import defaultdict
from pathlib import Path
from statistics import median

import analyze
import reserved

THREADS = {"WPD 2", "WPD auto", "libwebp z0 MT", "head z0 MT", "head MT", "ImageIO"}
SEED = 437219


def percentile(values, pc):
    nums = sorted(values)
    at = (len(nums) - 1) * pc / 100
    i = int(at)
    return nums[i] + (at - i) * (nums[min(len(nums) - 1, i + 1)] - nums[i])


def by_load(rows, kinds, ours, rival):
    """Choose one pass per original on load alone. Keep each pair together."""
    jobs = []
    for row in rows:
        jobs.append(
            [
                (
                    load,
                    sum(sample[s][ours] for s in kinds),
                    sum(sample[s][rival] for s in kinds),
                )
                for load, sample in zip(row["loads"], row["data"], strict=True)
            ]
        )
    result = {}
    for label, func in (("lowest", min), ("highest", max)):
        selected = [func(job, key=lambda a: a[0]) for job in jobs]
        load, own, other = zip(*selected, strict=True)
        result[label] = dict(
            originals=len(selected),
            load_pct_05_50_95=[percentile(load, k) for k in (5, 50, 95)],
            own_ms=sum(own),
            external_ms=sum(other),
            ratio=sum(other) / sum(own),
        )
    return result


def paired(group, ours, serial=False):
    encode = ours.startswith(("Fast", "Compact"))
    kinds = ("encode",) if encode else analyze.EXTERNAL
    summary = analyze.compare(group, kinds)
    rivals = sorted(
        set(summary["ms"]) - set(analyze.OWN) - (THREADS if serial else set())
    )
    rival = min(rivals, key=summary["ms"].get)
    populations = defaultdict(list)
    wins = [0] * 4
    ratios = []
    for row in group:
        runs = row["data"]
        one, other = [], []
        for sample in runs:
            one.append(sum(sample[s][ours] for s in kinds))
            other.append(sum(sample[s][rival] for s in kinds))
        populations[row["pool"]].append((median(one), median(other)))
        for s in kinds:
            ratios.append(row["typical"][s][rival] / row["typical"][s][ours])
            wins[sum(r[s][ours] < r[s][rival] for r in runs)] += 1
    low = min(min(summary["passes_ms"][k]) for k in rivals)
    high = max(summary["passes_ms"][ours])
    detail = dict(
        external=rival,
        jobs=len(ratios),
        wins_in_0_1_2_3_passes=wins,
        pct_05_50_95=[percentile(ratios, k) for k in (5, 50, 95)],
        primary_ratio=summary["ms"][rival] / summary["ms"][ours],
        by_load=by_load(group, kinds, ours, rival),
        quickest_external_pass_over_slowest_own_pass=low / high,
        median_collection_ratio=median(
            sum(v[1] for v in group) / sum(v[0] for v in group)
            for group in populations.values()
        ),
    )
    return populations, detail


def sample(populations, rounds):
    rand = random.Random(SEED)
    values = []
    groups = [populations[k] for k in sorted(populations)]
    for _ in range(rounds):
        quick = baseline = 0.0
        for items in groups:
            for a, b in rand.choices(items, k=len(items)):
                quick += a
                baseline += b
        values.append(baseline / quick)
    return [percentile(values, p) for p in (2.5, 50, 97.5)]


def assess(rows, repetitions):
    report = {}
    for key in ("Fast auto", "Fast 1", "Compact auto", "Quick auto", "Quick 1"):
        pop, stat = paired(rows, key, key.endswith(" 1"))
        stat["resampled_pct_025_50_975"] = sample(pop, repetitions)
        report[key] = stat
    return dict(images=len(rows), ratios=report)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--dest", type=Path, required=True)
    parser.add_argument("--label", default="qoi-native")
    parser.add_argument("--rounds", type=int, default=2000)
    parser.add_argument(
        "--split", type=Path, default=Path("evidence/diagnostic-split.json")
    )
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("Expected positive resampling rounds")
    rows, errors = analyze.load(args.dest, args.label)
    groups = {"all": rows}
    if args.label in ("qoi-native", "qoi-api"):
        _, valid = reserved.names(args.dest, json.loads(args.split.read_text()))
        groups["reserved"] = [row for row in rows if row["name"] in valid]
    result = dict(
        seed=SEED,
        replicates=args.rounds,
        issues=len(errors),
        load_method=(
            "Choose each original's pass with the lowest and highest recorded "
            "one-minute system load, breaking ties in pass order. Keep all codecs "
            "and all streams together each time. Use the same rival as the main "
            "comparison. The measurement follows each original and is a proxy "
            "for system load, which includes this benchmark."
        ),
        method="Resample original images within each collection, with replacement. One observation sums the streams for each original per pass and takes the median across passes. Fix the rival to the fastest eligible overall implementation for that comparison. Report ratios of summed times. Primary ratios take the median after summing, so their values can differ.",
        results={key: assess(subset, args.rounds) for key, subset in groups.items()},
    )
    path = args.dest / (args.label + "-stability.json")
    path.write_text(json.dumps(result, indent=2) + "\n")
    for key, report in result["results"].items():
        for name, stat in report["ratios"].items():
            print(
                key,
                name,
                stat["external"],
                stat["wins_in_0_1_2_3_passes"],
                *[round(x, 3) for x in stat["resampled_pct_025_50_975"]],
            )


if __name__ == "__main__":
    main()
