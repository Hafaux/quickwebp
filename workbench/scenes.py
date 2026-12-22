"""Pin a sample of game and editor documentation images before timing any codec."""

import argparse
import hashlib
import json
import subprocess
from pathlib import Path
from urllib.parse import quote

FOLDER = Path(".work/scenes")
# Pinned revision and SHA-256 of the ordered selection (path, blob id, file size).
SOURCES = {
    "openttd": (
        "OpenTTD/wiki-data",
        "761c212696b77f890f7120596a39d4da5a466d15",
        "d1faf77639f3754310694c88e8cbb54efea8ab65e96ae96973dd82f77ce26323",
    ),
    "godot": (
        "godotengine/godot-docs",
        "a272665d44635ec24da0d73835198b3273c58053",
        "9171c3ede40881683e338be2360ea396c5d272fa33e35b39327a6d64df3ed731",
    ),
}


def get_file(path, url):
    if path.exists():
        return path.read_bytes()
    temp = path.with_suffix(".part")
    subprocess.run(
        [
            "curl",
            "--retry",
            "3",
            "--max-time",
            "90",
            "--proto",
            "=https",
            "-fsSL",
            url,
            "-o",
            temp,
        ],
        check=True,
    )
    data = temp.read_bytes()
    temp.replace(path)
    return data


def selected(pool):
    repo, rev, expected = SOURCES[pool]
    path = FOLDER / (repo.split("/")[1] + ".tree.json")
    tree = json.loads(
        get_file(
            path, f"https://api.github.com/repos/{repo}/git/trees/{rev}?recursive=1"
        )
    )
    if tree["truncated"]:
        raise ValueError(f"Incomplete tree from {repo}")
    rows = [
        (r["path"], r["sha"], r["size"])
        for r in tree["tree"]
        if r["type"] == "blob"
        and 100000 <= r["size"] <= 2000000
        and r["path"].lower().endswith(".png")
        and (pool != "openttd" or "/Manual/" in r["path"])
    ]
    rows.sort(key=lambda t: hashlib.sha256(t[0].encode()).digest())
    selection = rows[:64]
    encoded = json.dumps(selection, separators=(",", ":")).encode()
    if hashlib.sha256(encoded).hexdigest() != expected or len(selection) != 64:
        raise ValueError(f"Different selection for {repo}")
    return selection


def png_files():
    FOLDER.mkdir(parents=True, exist_ok=True)
    for pool, (repo, rev, _) in SOURCES.items():
        for i, (name, oid, size) in enumerate(selected(pool), 1):
            url = f"https://raw.githubusercontent.com/{repo}/{rev}/{quote(name)}"
            path = FOLDER / (oid + ".png")
            data = get_file(path, url)
            if (
                len(data) != size
                or hashlib.sha1(f"blob {size}\0".encode() + data).hexdigest() != oid
            ):
                raise ValueError(f"Different image for {name}")
            yield pool, pool + "/" + name, data
            if i % 16 == 0:
                print(pool, i, "files verified", flush=True)


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--fetch-only", action="store_true")
    if cli.parse_args().fetch_only:
        for _ in png_files():
            pass
    else:
        import additional

        additional.prepare(FOLDER, png_files(), additional.records())
