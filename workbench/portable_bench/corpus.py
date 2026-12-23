"""Deterministic synthetic image generator and local user corpus loader."""

from __future__ import annotations

import hashlib
import json
import random
from dataclasses import dataclass
from pathlib import Path
from typing import Any

PILLOW_EXTENSIONS = {
    ".png",
    ".jpg",
    ".jpeg",
    ".bmp",
    ".tif",
    ".tiff",
    ".tga",
    ".ppm",
    ".pgm",
    ".gif",
}
WEBP_EXTENSIONS = {".webp"}
ALL_EXTENSIONS = WEBP_EXTENSIONS | PILLOW_EXTENSIONS

SYNTHETIC_DISCLAIMER = (
    "Synthetic procedural images for reproducible smoke checks and cross-machine "
    "sanity comparisons. They do not represent real photographs, artwork, or UI "
    "assets; use --corpus <dir> with your own files for workload decisions."
)
USER_DISCLAIMER = "User-supplied local image corpus."


@dataclass(frozen=True)
class ImageItem:
    name: str
    category: str
    width: int
    height: int
    rgba: bytes
    has_alpha: bool
    has_transparent_rgb: bool
    rgba_sha256: str
    source_format: str

    @property
    def pixels(self) -> int:
        return self.width * self.height

    @property
    def raw_bytes(self) -> int:
        return len(self.rgba)

    def metadata(self) -> dict[str, Any]:
        return {
            "name": self.name,
            "category": self.category,
            "width": self.width,
            "height": self.height,
            "pixels": self.pixels,
            "raw_rgba_bytes": self.raw_bytes,
            "has_alpha": self.has_alpha,
            "has_transparent_rgb": self.has_transparent_rgb,
            "rgba_sha256": self.rgba_sha256,
            "source_format": self.source_format,
        }


@dataclass(frozen=True)
class Corpus:
    kind: str  # "synthetic" or "user"
    synthetic: bool
    label: str
    disclaimer: str
    images: tuple[ImageItem, ...]
    skipped_files: tuple[dict[str, str], ...]
    manifest_sha256: str

    @property
    def total_pixels(self) -> int:
        return sum(img.pixels for img in self.images)

    @property
    def total_raw_bytes(self) -> int:
        return sum(img.raw_bytes for img in self.images)

    def metadata(self) -> dict[str, Any]:
        return {
            "kind": self.kind,
            "synthetic": self.synthetic,
            "label": self.label,
            "disclaimer": self.disclaimer,
            "image_count": len(self.images),
            "total_pixels": self.total_pixels,
            "total_raw_rgba_bytes": self.total_raw_bytes,
            "manifest_sha256": self.manifest_sha256,
            "images": [img.metadata() for img in self.images],
            "skipped_files": list(self.skipped_files),
        }


def analyze_alpha(rgba: bytes) -> tuple[bool, bool]:
    """Return (has_non_opaque_alpha, has_nonzero_rgb_under_zero_alpha)."""
    alpha = rgba[3::4]
    if alpha == b"\xff" * len(alpha):
        return False, False
    # Fast scan only when zero alpha exists.
    pos = alpha.find(0)
    if pos == -1:
        return True, False
    view = memoryview(rgba)
    while pos != -1:
        base = pos * 4
        if view[base] or view[base + 1] or view[base + 2]:
            return True, True
        pos = alpha.find(0, pos + 1)
    return True, False


def _make_item(
    name: str, category: str, width: int, height: int, rgba: bytes, source_format: str
) -> ImageItem:
    if type(rgba) is not bytes:
        rgba = bytes(rgba)
    if len(rgba) != width * height * 4:
        raise ValueError(
            f"RGBA length mismatch for {name}: {len(rgba)} != {width * height * 4}"
        )
    has_alpha, has_transparent_rgb = analyze_alpha(rgba)
    digest = hashlib.sha256(rgba).hexdigest()
    return ImageItem(
        name=name,
        category=category,
        width=width,
        height=height,
        rgba=rgba,
        has_alpha=has_alpha,
        has_transparent_rgb=has_transparent_rgb,
        rgba_sha256=digest,
        source_format=source_format,
    )


def _manifest_digest(images: list[ImageItem]) -> str:
    h = hashlib.sha256()
    for img in images:
        h.update(
            f"{img.name}|{img.width}x{img.height}|{img.rgba_sha256}\n".encode("utf-8")
        )
    return h.hexdigest()


def _synth_photo_gradient(width: int, height: int, seed: int) -> bytes:
    """Opaque smooth multi-tone gradient with deterministic dither and soft bands."""
    rng = random.Random(seed)
    buf = bytearray(width * height * 4)
    # Build deterministic row-level gradients plus subtle per-row noise tiles.
    noise_tile = rng.randbytes(width * 4)
    row_x_r = bytes((x * 255) // max(1, width - 1) for x in range(width))
    row_x_b = bytes(
        ((width - 1 - x) * 200 + (x * 7 % 55)) // max(1, width - 1)
        for x in range(width)
    )
    for y in range(height):
        gy = (y * 255) // max(1, height - 1)
        band = ((y // 19) * 23) & 63
        shift = ((y * 37) % width) * 4
        row = bytearray(width * 4)
        row[0::4] = bytes(
            min(
                255,
                max(
                    0,
                    (row_x_r[x] * 3 + gy) // 4
                    + ((noise_tile[(shift + x * 4) % len(noise_tile)] & 15) - 8),
                ),
            )
            for x in range(width)
        )
        row[1::4] = bytes(
            min(255, max(0, (gy * 3 + ((x * 3 + y) & 63)) // 4 + (band >> 1)))
            for x in range(width)
        )
        row[2::4] = bytes(
            min(
                255,
                max(
                    0,
                    (
                        row_x_b[x]
                        + (255 - gy)
                        + ((noise_tile[(shift + x * 4 + 2) % len(noise_tile)] & 15) - 8)
                    )
                    // 2,
                ),
            )
            for x in range(width)
        )
        row[3::4] = b"\xff" * width
        start = y * width * 4
        buf[start : start + width * 4] = row
    return bytes(buf)


def _synth_ui_screenshot(width: int, height: int, seed: int) -> bytes:
    """Opaque UI-like layout: flat surfaces, sharp borders, repeating text-like bars."""
    rng = random.Random(seed)
    buf = bytearray(b"\xf4\xf6\xf9\xff" * (width * height))
    stride = width * 4

    def fill_rect(x0: int, y0: int, x1: int, y1: int, rgba4: bytes) -> None:
        x0 = max(0, min(width, x0))
        x1 = max(x0, min(width, x1))
        y0 = max(0, min(height, y0))
        y1 = max(y0, min(height, y1))
        row_bytes = rgba4 * (x1 - x0)
        for y in range(y0, y1):
            off = y * stride + x0 * 4
            buf[off : off + len(row_bytes)] = row_bytes

    # Top bar and sidebar.
    top_h = max(24, height // 12)
    side_w = max(80, width // 5)
    fill_rect(0, 0, width, top_h, b"\x1f\x29\x37\xff")
    fill_rect(0, top_h, side_w, height, b"\xe5\xe9\xf0\xff")
    fill_rect(side_w, top_h, side_w + 2, height, b"\xc8\xd0\xdc\xff")

    # Cards with crisp 1px borders and simulated text glyphs.
    card_colors = (
        b"\xff\xff\xff\xff",
        b"\xfb\xfc\xfe\xff",
        b"\xee\xf5\xff\xff",
    )
    margin = 16
    card_w = max(64, (width - side_w - margin * 3) // 2)
    card_h = max(48, (height - top_h - margin * 4) // 3)
    for r in range(3):
        for c in range(2):
            cx = side_w + margin + c * (card_w + margin)
            cy = top_h + margin + r * (card_h + margin)
            fill_rect(cx, cy, cx + card_w, cy + card_h, b"\xb8\xc2\xd0\xff")
            fill_rect(
                cx + 1,
                cy + 1,
                cx + card_w - 1,
                cy + card_h - 1,
                card_colors[(r + c) % len(card_colors)],
            )
            # Header accent stripe
            fill_rect(cx + 10, cy + 10, cx + card_w - 10, cy + 18, b"\x25\x63\xeb\xff")
            # Simulated text rows (alternating ink dashes)
            for line_y in range(cy + 26, min(cy + card_h - 8, height - 4), 10):
                px = cx + 10
                while px < cx + card_w - 24:
                    seg = rng.randint(6, 22)
                    fill_rect(
                        px,
                        line_y,
                        min(px + seg, cx + card_w - 12),
                        line_y + 3,
                        b"\x33\x41\x55\xff",
                    )
                    px += seg + rng.randint(4, 10)
    return bytes(buf)


def _synth_alpha_cutout(width: int, height: int, seed: int) -> bytes:
    """Sprite/cutout with hidden RGB under A=0, smooth anti-aliased edge, textured interior."""
    rng = random.Random(seed)
    buf = bytearray(width * height * 4)
    cx = width // 2
    cy = height // 2
    outer = min(width, height) * 42 // 100
    inner = max(8, outer - 18)
    outer_sq = outer * outer
    inner_sq = inner * inner
    noise = rng.randbytes(width * 4)

    for y in range(height):
        dy = y - cy
        dy2 = dy * dy
        row = bytearray(width * 4)
        for x in range(width):
            dx = x - cx
            d2 = dx * dx + dy2
            off = x * 4
            if d2 >= outer_sq:
                # Fully transparent pixel with deliberate non-zero hidden RGB!
                row[off] = (x * 5 + y * 3) & 255
                row[off + 1] = (x * 7 ^ y * 11) & 255
                row[off + 2] = (173 + x + y) & 255
                row[off + 3] = 0
            elif d2 <= inner_sq:
                # Opaque textured interior
                n = noise[(off + y * 13) % len(noise)]
                row[off] = (40 + ((x * 2 + y) & 127) + (n & 31)) & 255
                row[off + 1] = (120 + ((x ^ y) & 63) + (n & 15)) & 255
                row[off + 2] = (200 - ((y * 120) // max(1, height))) & 255
                row[off + 3] = 255
            else:
                # Smooth semi-transparent anti-aliased transition (1..254)
                span = max(1, outer_sq - inner_sq)
                alpha = max(1, min(254, ((outer_sq - d2) * 254) // span))
                row[off] = 235
                row[off + 1] = 145
                row[off + 2] = 60
                row[off + 3] = alpha
        start = y * width * 4
        buf[start : start + width * 4] = row
    return bytes(buf)


def _synth_texture_odd(width: int, height: int, seed: int) -> bytes:
    """Complex procedural texture with odd dimensions and varying partial alpha bands."""
    rng = random.Random(seed)
    # Mix deterministic pseudo-noise with structured periodic patterns so both
    # lossless and lossy encoders face realistic high-entropy detail.
    raw = bytearray(rng.randbytes(width * height * 4))
    for y in range(height):
        row_start = y * width * 4
        band = (y // 16) % 4
        for x in range(width):
            i = row_start + x * 4
            wave = ((x * 13 + y * 7) ^ ((x >> 2) * 29)) & 255
            raw[i] = (raw[i] // 2 + wave // 2) & 255
            raw[i + 1] = (raw[i + 1] // 2 + ((wave + 85) & 255) // 2) & 255
            raw[i + 2] = (raw[i + 2] // 2 + ((wave + 170) & 255) // 2) & 255
            if band == 0:
                raw[i + 3] = 255
            elif band == 1:
                raw[i + 3] = ((x * 7 + y * 3) % 254) + 1
            elif band == 2:
                raw[i + 3] = 0 if (x % 17 < 4) else 255
            else:
                raw[i + 3] = 192 if ((x // 8 + y // 8) % 2 == 0) else 64
    return bytes(raw)


def generate_synthetic_corpus(profile: str = "smoke") -> Corpus:
    """Generate a deterministic synthetic RGBA corpus for the chosen profile."""
    if profile == "smoke":
        specs = [
            (
                "synth_photo_640x480",
                "photo-like",
                640,
                480,
                _synth_photo_gradient,
                1001,
            ),
            ("synth_ui_640x480", "ui-like", 640, 480, _synth_ui_screenshot, 1002),
            (
                "synth_alpha_512x512",
                "alpha-cutout",
                512,
                512,
                _synth_alpha_cutout,
                1003,
            ),
            (
                "synth_texture_509x383",
                "texture-odd",
                509,
                383,
                _synth_texture_odd,
                1004,
            ),
        ]
    elif profile in ("standard", "full"):
        specs = [
            (
                "synth_photo_1280x960",
                "photo-like",
                1280,
                960,
                _synth_photo_gradient,
                2001,
            ),
            ("synth_ui_1280x720", "ui-like", 1280, 720, _synth_ui_screenshot, 2002),
            (
                "synth_alpha_1024x1024",
                "alpha-cutout",
                1024,
                1024,
                _synth_alpha_cutout,
                2003,
            ),
            (
                "synth_texture_1021x761",
                "texture-odd",
                1021,
                761,
                _synth_texture_odd,
                2004,
            ),
        ]
    else:
        raise ValueError(f"Unknown synthetic profile: {profile!r}")

    items = [
        _make_item(name, category, w, h, fn(w, h, seed), "synthetic")
        for name, category, w, h, fn, seed in specs
    ]
    return Corpus(
        kind="synthetic",
        synthetic=True,
        label=f"synthetic-{profile}-v1",
        disclaimer=SYNTHETIC_DISCLAIMER,
        images=tuple(items),
        skipped_files=(),
        manifest_sha256=_manifest_digest(items),
    )


def _discover_files(paths: list[Path]) -> list[tuple[Path, str]]:
    found: list[tuple[Path, str]] = []
    for root in paths:
        if root.is_file():
            found.append((root, root.name))
        elif root.is_dir():
            for path in sorted(root.rglob("*")):
                if path.is_file() and not path.name.startswith("."):
                    rel = path.relative_to(root).as_posix()
                    found.append((path, rel))
        else:
            raise FileNotFoundError(f"Corpus path does not exist: {root}")
    found.sort(key=lambda pair: pair[1])
    return found


def load_user_corpus(
    paths: list[Path],
    *,
    quickwebp_mod: Any,
    pillow_available: bool,
    max_images: int | None = None,
    max_pixels: int = 32_000_000,
) -> Corpus:
    """Load local user images (.webp via QuickWebP, other formats via optional Pillow)."""
    discovered = _discover_files(paths)
    items: list[ImageItem] = []
    skipped: list[dict[str, str]] = []

    pil_image = None
    if pillow_available:
        from PIL import Image as pil_image  # type: ignore[no-redef]

    with quickwebp_mod.Codec(threads=0) as codec:
        for path, rel_name in discovered:
            if max_images is not None and len(items) >= max_images:
                break
            ext = path.suffix.lower()
            if ext not in ALL_EXTENSIONS:
                skipped.append(
                    {
                        "name": rel_name,
                        "reason": f"unsupported extension {ext or '(none)'}",
                    }
                )
                continue

            if ext in WEBP_EXTENSIONS:
                try:
                    raw_file = path.read_bytes()
                    w, h, pixels = codec.decode(raw_file, max_pixels=max_pixels)
                    if w > 16383 or h > 16383:
                        skipped.append(
                            {
                                "name": rel_name,
                                "reason": f"dimensions {w}x{h} exceed lossy WebP 16383 limit",
                            }
                        )
                        continue
                    items.append(
                        _make_item(rel_name, "user", w, h, bytes(pixels), "webp")
                    )
                except Exception as exc:
                    skipped.append(
                        {
                            "name": rel_name,
                            "reason": f"WebP decode failed (animated or invalid): {exc}",
                        }
                    )
                continue

            if pil_image is None:
                skipped.append(
                    {
                        "name": rel_name,
                        "reason": "Pillow is not installed; install Pillow to load non-WebP images",
                    }
                )
                continue

            try:
                with pil_image.open(path) as im:
                    if (
                        getattr(im, "is_animated", False)
                        or getattr(im, "n_frames", 1) > 1
                    ):
                        skipped.append(
                            {
                                "name": rel_name,
                                "reason": "animated image outside still WebP scope",
                            }
                        )
                        continue
                    w, h = im.size
                    if w * h > max_pixels:
                        skipped.append(
                            {
                                "name": rel_name,
                                "reason": f"image pixels ({w}x{h}) exceed max_pixels ({max_pixels})",
                            }
                        )
                        continue
                    if w > 16383 or h > 16383:
                        skipped.append(
                            {
                                "name": rel_name,
                                "reason": f"dimensions {w}x{h} exceed lossy WebP 16383 limit",
                            }
                        )
                        continue
                    rgba = im.convert("RGBA").tobytes()
                items.append(_make_item(rel_name, "user", w, h, rgba, ext.lstrip(".")))
            except Exception as exc:
                skipped.append(
                    {"name": rel_name, "reason": f"failed to load image: {exc}"}
                )

    if not items:
        raise ValueError(
            f"No eligible still images loaded from {[str(p) for p in paths]} "
            f"(skipped {len(skipped)} files)."
        )

    return Corpus(
        kind="user",
        synthetic=False,
        label="user-local",
        disclaimer=USER_DISCLAIMER,
        images=tuple(items),
        skipped_files=tuple(skipped),
        manifest_sha256=_manifest_digest(items),
    )


def save_corpus_pack(corpus: Corpus, pack_dir: Path) -> Path:
    """Serialize prepared RGBA inputs once so isolated worker subprocesses load fast."""
    pack_dir.mkdir(parents=True, exist_ok=True)
    blob_path = pack_dir / "corpus_rgba.bin"
    manifest_path = pack_dir / "corpus_manifest.json"
    entries: list[dict[str, Any]] = []
    offset = 0
    with blob_path.open("wb") as fh:
        for img in corpus.images:
            fh.write(img.rgba)
            length = len(img.rgba)
            entries.append(
                {
                    "name": img.name,
                    "category": img.category,
                    "width": img.width,
                    "height": img.height,
                    "offset": offset,
                    "length": length,
                    "has_alpha": img.has_alpha,
                    "has_transparent_rgb": img.has_transparent_rgb,
                    "rgba_sha256": img.rgba_sha256,
                    "source_format": img.source_format,
                }
            )
            offset += length
    manifest = {
        "blob_file": blob_path.name,
        "kind": corpus.kind,
        "synthetic": corpus.synthetic,
        "label": corpus.label,
        "manifest_sha256": corpus.manifest_sha256,
        "images": entries,
    }
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    return manifest_path


def load_corpus_pack(manifest_path: Path) -> list[ImageItem]:
    """Load pre-packed RGBA images into exact `bytes` objects."""
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    blob_path = manifest_path.parent / manifest["blob_file"]
    items: list[ImageItem] = []
    # Reading the entire pack and then slicing it would briefly double the
    # corpus footprint and mask the codec's peak working set.
    with blob_path.open("rb") as fh:
        for entry in manifest["images"]:
            fh.seek(entry["offset"])
            rgba = fh.read(entry["length"])
            if (
                len(rgba) != entry["length"]
                or hashlib.sha256(rgba).hexdigest() != entry["rgba_sha256"]
            ):
                raise ValueError(f"Corrupt packed input: {entry['name']}")
            items.append(
                ImageItem(
                    name=entry["name"],
                    category=entry["category"],
                    width=entry["width"],
                    height=entry["height"],
                    rgba=rgba,
                    has_alpha=entry["has_alpha"],
                    has_transparent_rgb=entry["has_transparent_rgb"],
                    rgba_sha256=entry["rgba_sha256"],
                    source_format=entry["source_format"],
                )
            )
    return items
