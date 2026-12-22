"""Build the offline lossy comparison and summary from the release records."""

import argparse
import json
from pathlib import Path

import summarize

GROUPS = {
    "core": ("all", "opaque", "alpha", "photos", "tiny", "large"),
    "field": ("all",),
    "video": ("all",),
    "wpd": ("all", "official"),
}


def collect(folder):
    results = {}
    machine = None
    for suite, groups in GROUPS.items():
        paths = sorted(folder.glob(suite + "-*.jsonl.gz"))
        if (folder / f"{suite}.jsonl.gz").is_file():
            paths.append(folder / f"{suite}.jsonl.gz")
        if not paths:
            raise ValueError(f"No {suite} measurements in {folder}")
        meta, runs, tail = summarize.load(paths)
        if meta["suite"] != suite or meta["limit"] is not None:
            raise ValueError(f"Expected a complete {suite} comparison")
        signature = {
            k: meta[k] for k in ("commit", "machine", "os", "hashes", "quality")
        }
        if machine is None:
            machine = signature
        if machine != signature:
            raise ValueError(f"Different builds, machine or quality in {suite}")
        kinds = ([] if suite == "wpd" else ["encode"]) + meta["sources"]
        results[suite] = {"files": [p.name for p in paths], "totals": tail}
        for group in groups:
            inputs = summarize.pool(runs[0], group)
            results[suite][group] = {
                k: summarize.summarize(runs, k, inputs) for k in kinds
            }
    return {"build": machine, "results": results}


def chart(record):
    build = record["build"]
    data = {"machine": build["machine"], "quality": build["quality"], "groups": {}}
    for group in GROUPS["core"]:
        run = record["results"]["core"][group]
        e = run["encode"]
        row = dict(
            count=e["count"],
            pixels=e["pixels"],
            sizes=[e["players"][k]["bytes"] for k in ("Quick", "Head")],
            times={},
        )
        for k in ("encode", "google4", "google0", "quick"):
            op = run[k]
            table, match, single = op["players"], op["matching"], op["single_worker"]
            best, one = match["fastest"], single["fastest"]
            row["times"][k] = {
                "auto": [
                    table["Quick"]["ms"],
                    best,
                    table[best]["ms"],
                    table[best]["quick_wins"],
                ],
                "single": [
                    table["Quick1"]["ms"],
                    one,
                    table[one]["ms"],
                    single["wins"],
                ],
                "each": [
                    table["Quick"]["ms"],
                    "each",
                    match["per_image_ms"],
                    match["per_image_wins"],
                ],
            }
        data["groups"][group] = row
    template = Path(__file__).with_name("results.html").read_text()
    payload = json.dumps(data, separators=(",", ":"), allow_nan=False)
    return template.replace("/*RECORD*/null", payload.replace("<", r"\u003c"))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("records", type=Path)
    parser.add_argument("html", type=Path)
    parser.add_argument("--summary", type=Path)
    args = parser.parse_args()
    record = collect(args.records)
    page = chart(record)
    if args.summary:
        args.summary.write_text(json.dumps(record, indent=2, allow_nan=False) + "\n")
    args.html.parent.mkdir(exist_ok=True, parents=True)
    args.html.write_text(page)
    print(
        f"Saved {args.html} for {record['results']['core']['totals']['count']} images"
    )


if __name__ == "__main__":
    main()
