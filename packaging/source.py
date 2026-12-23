"""Build a reproducible QuickWebP source ZIP from a Git commit."""

import argparse
import hashlib
import io
import re
import subprocess
import tarfile
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / ".work/release/QuickWebP-source.zip"
LOCAL_PATH = re.compile(
    rb"/(?:Users|Volumes|home|var/folders)/|[A-Za-z]:[\\/]+Users[\\/]+"
)


def snapshot(revision):
    """Use committed bytes and mode bits, including in a dirty working tree."""

    def git(*args):
        return subprocess.check_output(["git", *args], cwd=ROOT)

    if Path(git("rev-parse", "--show-toplevel").decode().strip()).resolve() != ROOT:
        raise ValueError("Run from a QuickWebP Git checkout")
    commit = git("rev-parse", "--verify", "--end-of-options", revision + "^{commit}")
    source = git("archive", "--format=tar", commit.decode().strip())
    files = {"REVISION.txt": (commit, False)}
    with tarfile.open(fileobj=io.BytesIO(source)) as archive:
        for entry in archive:
            if entry.isdir():
                continue
            if (
                not entry.isfile()
                or entry.name in files
                or entry.name == "SHA256SUMS.txt"
            ):
                raise ValueError(f"Unexpected source entry {entry.name}")
            data = archive.extractfile(entry).read()
            if LOCAL_PATH.search(data):
                raise ValueError(f"Review local path in {entry.name}")
            files[entry.name] = (data, bool(entry.mode & 0o111))
    return files


def package(target, revision="HEAD"):
    files = snapshot(revision)
    checksums = "".join(
        f"{hashlib.sha256(data).hexdigest()}  {name}\n"
        for name, (data, _) in sorted(files.items())
    )
    files["SHA256SUMS.txt"] = (checksums.encode(), False)
    target.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=target.parent) as tmp:
        tmpfile = Path(tmp) / target.name
        with zipfile.ZipFile(tmpfile, "w") as archive:
            for name, (data, executable) in sorted(files.items()):
                entry = zipfile.ZipInfo("QuickWebP/" + name)
                entry.create_system = 3
                entry.external_attr = (0o100755 if executable else 0o100644) << 16
                archive.writestr(entry, data, compress_type=zipfile.ZIP_DEFLATED)
        with zipfile.ZipFile(tmpfile) as archive:
            for name, (data, _) in files.items():
                if archive.read("QuickWebP/" + name) != data:
                    raise ValueError(f"Source mismatch in {name}")
        tmpfile.replace(target)
    with target.open("rb") as stream:
        print(f"{hashlib.file_digest(stream, 'sha256').hexdigest()}  {target}")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("--out", type=Path, default=OUT)
    cli.add_argument(
        "--revision", default="HEAD", help="Git commit or tag (default HEAD)"
    )
    args = cli.parse_args()
    package(args.out, args.revision)
