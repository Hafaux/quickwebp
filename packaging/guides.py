"""Build offline manuals that link to files inside the native distribution."""

import re
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def write_guides(root: Path, *, windows: bool) -> None:
    header = "quickwebp.h" if windows else "include/quickwebp/quickwebp.h"
    destinations = {
        "quickwebp.h": header,
        "check_link.c": "check_link.c" if windows else "tests/check_link.c",
        "embedding.c": "embedding.c" if windows else "tests/native/embedding.c",
        "SECURITY.md": "SECURITY.md",
        "codec.md": "CODEC.md",
    }

    def link(match):
        label, url = match.groups()
        if url.startswith(("https://", "http://", "#")):
            return match.group()
        path, sep, anchor = url.partition("#")
        target = destinations.get(Path(path).name)
        # Keep the text of source-only references without shipping a broken link.
        return f"[{label}]({target}{sep}{anchor})" if target else label

    def render(path, end=None):
        text = (ROOT / path).read_text(encoding="utf-8")
        if windows:
            text = text.replace("QuickWebP::quickwebp", "libquickwebp.dll.a")
        if end:
            text = text.partition(end)[0]
        return re.sub(r"\[([^\]\n]+)\]\(([^ )\n]+)\)", link, text).rstrip() + "\n"

    def save(name, value):
        (root / name).write_text(value, encoding="utf-8", newline="\n")

    save("CLI.md", render("cli/README.md"))
    save("CODEC.md", render("docs/codec.md"))
    if windows:
        destinations["README.md"] = "CLI.md"
        save(
            "README.md", render("packaging/windows/README.md", "## Rebuild from source")
        )
