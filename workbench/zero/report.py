"""Check proof identities and reconstruct integrated Zerolang timings from samples."""

import argparse
import gzip
import json
import math
from collections import defaultdict
from pathlib import Path
from statistics import median


def proofs(folder, encoder, decoder):
    def load(name):
        return json.loads((folder / f"{name}.json").read_text())

    eq, row = load("equivalence"), load("row-equations")
    ids = dict(
        equal64=encoder["equal64"],
        neighbors=encoder["neighbors"],
        rows=decoder["leaf_sha256"],
    )
    for name, digest in ids.items():
        check = load("verified" if name == "equal64" else name + "-verified")
        if not check["ok"] or check["waived"] or check["disagreements"]:
            raise ValueError(f"{name} did not verify cleanly")
        if check["leaf"]["sha256"] != "sha256:" + digest:
            raise ValueError(f"{name} bytes differ from the benchmark")
        if name == "rows":
            if (
                row["sha256"] != digest
                or row["output_bytes"] != 768
                or row["differing_equations"]
                or not row["changed_control"]
            ):
                raise ValueError("Unexpected decoder equations")
        else:
            if eq[name + "_sha256"] != digest or eq[name]["wrong_permutation"] != "sat":
                raise ValueError(f"{name} proof or control mismatch")
            if not eq[name]["paths"] or any(
                p["counterexample"] != "unsat" for p in eq[name]["paths"]
            ):
                raise ValueError(f"Unverified path in {name}")
    return ids


def scores(folder, name, totals, rounds):
    passes = defaultdict(list)
    with gzip.open(folder / f"{name}.jsonl.gz") as stream:
        for line in stream:
            sample = json.loads(line)
            key = sample["run"], sample.get("mode", 2), sample["threads"]
            passes[key].append(sample)
    reference = None
    sums = defaultdict(list)
    for result in totals:
        run, mode, workers = result["run"], result.get("mode", 2), result["threads"]
        rows = passes.pop((run, mode, workers))
        ids = {(r.get("group"), r["name"]) for r in rows}
        if reference is None:
            reference = ids
        if (
            ids != reference
            or len(ids) != len(rows)
            or len(rows) != result.get("images", result.get("count"))
        ):
            raise ValueError("Inconsistent original images across runs")
        if mode == 2:
            if (
                sum(r["blocks"] for r in rows) != result["blocks"]
                or sum(r["blocks"] > 0 for r in rows) != result["used"]
            ):
                raise ValueError("Wrong number of exercised blocks")
        for r in rows:
            if r["ms"].keys() != result["ms"].keys() or any(
                len(samples) != rounds
                or not all(math.isfinite(x) and x > 0 for x in samples)
                for samples in r["ms"].values()
            ):
                raise ValueError("Missing or invalid times")
        for codec, target in result["ms"].items():
            ms = sum(median(r["ms"][codec]) for r in rows)
            if not math.isclose(ms, target, rel_tol=1e-10):
                raise ValueError(f"Different aggregate for {codec}")
        sums[(mode, workers)].append(result["ms"])
    if passes:
        raise ValueError("Unreported measurements")
    report = {}
    for (mode, workers), entries in sorted(sums.items()):
        label = ("fast", "compact", "decode")[mode] + (
            " serial" if workers else " auto"
        )
        times = {key: median(r[key] for r in entries) for key in entries[0]}
        baseline = times["production"]
        ratios = {
            key: [r[key] / r["production"] for r in entries] for key in entries[0]
        }
        report[label] = dict(
            images=len(reference), ms=times, relative_time_per_pass=ratios
        )
        print(
            label,
            f"C {baseline:.3f} ms",
            *(
                f"{k} {v:.3f} ms"
                for k, v in times.items()
                if k in ("one_mask", "two_masks", "three_c", "three_zero")
            ),
        )
    return report


def main(folder):
    enc = json.loads((folder / "inside.json").read_text())
    dec = json.loads((folder / "decoder.json").read_text())
    result = dict(
        sha256=proofs(folder, enc, dec),
        timings={
            **scores(folder, "inside", enc["results"], enc["rounds"]),
            **scores(folder, "rows", dec["passes"], dec["samples"]),
        },
    )
    (folder / "summary.json").write_text(json.dumps(result, indent=2) + "\n")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--dest", type=Path, default=Path(".work/zero"))
    main(cli.parse_args().dest)
