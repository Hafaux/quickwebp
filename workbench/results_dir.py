"""Verification evidence can go in a separate replay directory."""

import os
from pathlib import Path


def artifact(name):
    folder = Path(os.environ.get("QUICKWEBP_RESULTS", ".work/replay"))
    folder.mkdir(exist_ok=True, parents=True)
    return folder / name
