"""Bundle the source tree and optional completed benchmark records, excluding caches."""

import argparse
import hashlib
import json
import re
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / ".work/release"
PROJECT = "QuickWebP"
SOURCE = {
    ".c",
    ".cpp",
    ".html",
    ".webp",
    ".h",
    ".sh",
    ".py",
    ".md",
    ".go",
    ".rs",
    ".toml",
    ".lock",
    ".def",
    ".hex",
    ".patch",
    ".sha256",
    ".json",
    ".csv",
    ".gz",
}
RECORDS = (".json", ".json.gz", ".jsonl.gz", ".csv")


def files():
    for item in ROOT.iterdir():
        if item.is_symlink() or not item.is_file():
            continue
        if item.name in (
            "LICENSE",
            "NOTICE",
            ".gitattributes",
            ".gitignore",
            ".ruff.toml",
        ) or (not item.name.startswith(".") and item.suffix in SOURCE):
            yield item
    for folder in (
        "native",
        "lossy",
        "third_party/libwebp",
        "sprites",
        "workbench",
        "tests",
        "docs",
        "evidence",
    ):
        for path in (ROOT / folder).rglob("*"):
            rel = path.relative_to(ROOT)
            if path.is_symlink() or "target" in rel.parts or "__pycache__" in rel.parts:
                continue
            required = (
                rel.as_posix() == "workbench/pins/vp8.txt"
                or folder == "third_party/libwebp"
                and path.name in ("COPYING", "PATENTS", "AUTHORS")
            )
            if (
                path.is_file()
                and (required or path.suffix in SOURCE)
                and not path.name.startswith(".")
            ):
                yield path


def add_run(selected, spec):
    label, _, location = spec.partition("=")
    src = Path(location)
    if (
        not re.fullmatch(r"[a-z0-9][a-z0-9-]*", label)
        or not location
        or not src.is_dir()
    ):
        raise ValueError(f"Expected label=directory, found {spec!r}")
    dest = f"records/{label}/"
    if any(key.startswith(dest) for key in selected):
        raise ValueError(f"Duplicate record label {label}")
    if any(src.glob("*.part")):
        raise ValueError(f"Unfinished run in {src}")
    for path in sorted(src.iterdir()):
        if path.is_file() and not path.is_symlink() and path.name.endswith(RECORDS):
            selected[dest + path.name] = path
    if not any(key.startswith(dest) for key in selected):
        raise ValueError(f"No records in {src}")


def check_run(folder, selected):
    freeze = json.loads((folder / "freeze.json").read_text())
    for name, expected in freeze["sources"].items():
        if name not in selected or digest(selected[name]) != expected:
            raise ValueError(f"Source differs from recorded build in {name}")
    for label in ("qoi-native", "qoi-api", "dev-native", "dev-api"):
        for suffix in ("report.json", "1.jsonl.gz", "2.jsonl.gz", "3.jsonl.gz"):
            if not (folder / f"{label}-{suffix}").is_file():
                raise ValueError(f"Missing result {label}-{suffix}")


def digest(path):
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def write(z, name, data, executable=False):
    entry = zipfile.ZipInfo(PROJECT + "/" + name, (2026, 1, 1, 0, 0, 0))
    entry.create_system = 3
    entry.external_attr = (0o100755 if executable else 0o100644) << 16
    entry.compress_type = (
        zipfile.ZIP_STORED if name.endswith(".gz") else zipfile.ZIP_DEFLATED
    )
    z.writestr(entry, data)


def package(target, primary, extras):
    selected = {p.relative_to(ROOT).as_posix(): p for p in files()}
    if primary:
        check_run(primary, selected)
        add_run(selected, f"main={primary}")
    for spec in extras:
        add_run(selected, spec)
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
        tmpfile = Path(tmp) / target.name
        checksums = []
        with zipfile.ZipFile(tmpfile, "w") as archive:
            for name, path in sorted(selected.items()):
                data = path.read_bytes()
                if not name.endswith(".gz") and re.search(
                    rb"/(?:Users|Volumes)/", data
                ):
                    raise ValueError(f"Review local path in {name}")
                write(archive, name, data, executable=bool(path.stat().st_mode & 0o111))
                checksums.append(f"{hashlib.sha256(data).hexdigest()}  {name}\n")
            write(archive, "SHA256SUMS.txt", "".join(checksums).encode())
        with zipfile.ZipFile(tmpfile) as archive:
            if len(archive.namelist()) != len(selected) + 1:
                raise ValueError("File count mismatch")
            manifest = archive.read(PROJECT + "/SHA256SUMS.txt").decode()
            for line in manifest.splitlines():
                expected, name = line.split("  ", 1)
                if (
                    hashlib.sha256(archive.read(PROJECT + "/" + name)).hexdigest()
                    != expected
                ):
                    raise ValueError(f"Checksum mismatch in {name}")
        tmpfile.replace(target)
    print(f"{digest(target)}  {target}  ({len(selected)} files)")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--out", type=Path, default=OUT / "QuickWebP-source.zip")
    cli.add_argument(
        "--main", type=Path, help="Completed run matching the bundled source"
    )
    cli.add_argument("--record", action="append", default=[], metavar="label=directory")
    args = cli.parse_args()
    package(args.out, args.main, args.record)
