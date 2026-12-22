"""Translation units shared by the Apple Silicon and Windows x64 builds."""

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
UPSTREAM = ROOT / "third_party/libwebp"
INCLUDED = {
    # These are included once from the indicated files in lossy/.
    "webp_enc.c",
    "analysis_enc.c",
    "frame_enc.c",
    "quant_enc.c",
    "tree_enc.c",
    "syntax_enc.c",
    "enc_neon.c",  # encode.c and its private headers
    "picture_csp_enc.c",  # color.c
    "tree_dec.c",
    "frame_dec.c",
    "vp8_dec.c",  # decode.c
}
SIMD = {
    "arm64": {"neon"},
    "sse2": {"sse2"},
    "ssse3": {"sse2"},
    "avx2": {"sse2", "sse41", "avx2"},
}


def sources(arch, reference=False):
    if not reference:
        yield from sorted((ROOT / "lossy").glob("*.c"))
    for source in sorted(UPSTREAM.rglob("*.c")):
        if not reference and source.name in INCLUDED:
            continue
        variant = source.stem.rsplit("_", 1)[-1]
        if variant in ("neon", "sse2", "sse41", "avx2") and variant not in SIMD[arch]:
            continue
        yield source


if __name__ == "__main__":
    for path in sources(sys.argv[1], "--reference" in sys.argv):
        print(path.relative_to(ROOT))
