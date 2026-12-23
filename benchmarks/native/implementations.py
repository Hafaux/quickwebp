"""Names are shared by all timing and reporting tools."""

from corpus import bench

previous = bench.library("previous")
# Also specify the expected stream for each lossless encoder.
encoders = {
    "Fast 1": (bench.tuned, 0, 1, "quick_fast"),
    "Fast 2": (bench.tuned, 0, 2, "quick_fast"),
    "Fast auto": (bench.tuned, 0, 0, "quick_fast"),
    "Compact 1": (bench.tuned, 1, 1, "compact"),
    "Compact 2": (bench.tuned, 1, 2, "compact"),
    "Compact auto": (bench.tuned, 1, 0, "compact"),
    "Previous": (previous, 0, 1, "fast"),
    "WLL Fast": (bench.stock, 0, 1, "fast"),
    "libwebp z0": (bench.stock, 1, 1, "z0"),
    "libwebp z0 MT": (bench.stock, 1, 2, "z0mt"),
    "zenwebp": (bench.challengers, 0, 1, "zen"),
    "image-webp": (bench.challengers, 1, 1, "rust"),
    "libwebp z6": (bench.stock, 7, 1, "z6"),
}
decoders = {
    "Quick 1": (bench.tuned, 0, 1),
    "Quick 2": (bench.tuned, 0, 2),
    "Quick auto": (bench.tuned, 0, 0),
    "Previous": (previous, 0, 2),
    "WLL": (bench.stock, 0, 1),
    "WPD 1": (bench.stock, 2, 1),
    "WPD 2": (bench.stock, 2, 2),
    "WPD auto": (bench.stock, 2, 0),
    "ImageIO": (bench.stock, 3, 0),
    "libwebp": (bench.stock, 1, 1),
    "zenwebp": (bench.challengers, 0, 1),
    "image-webp": (bench.challengers, 1, 1),
}


def codec(key, encode):
    options = encoders if encode else decoders
    return bench.Codec(*options[key][:3])
