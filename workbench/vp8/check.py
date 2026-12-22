"""Independent checks for the quality metrics and adapter conventions."""

import math
import random

import controls
import inputs


def compare(w, h, ref, got):
    def visible(src, i):
        r, g, b, a = src[4 * i : 4 * i + 4]
        p = [round(c * a / 255) for c in (r, g, b)]
        luma = (sum(c * k for c, k in zip(p, (299, 587, 114))) + 500) // 1000
        return p, luma

    sse = total = 0
    for y in range(0, h, 8):
        for x in range(0, w, 8):
            a, b = [], []
            for j in range(y, min(y + 8, h)):
                for i in range(x, min(x + 8, w)):
                    p, r = visible(ref, j * w + i)
                    q, s = visible(got, j * w + i)
                    sse += sum((c - d) ** 2 for c, d in zip(p, q))
                    a.append(r)
                    b.append(s)
            n = len(a)
            u, v = sum(a) / n, sum(b) / n
            variance = sum((k - u) ** 2 + (m - v) ** 2 for k, m in zip(a, b)) / n
            covariance = sum((k - u) * (m - v) for k, m in zip(a, b)) / n
            lum = (2 * u * v + 2.55**2) / (u**2 + v**2 + 2.55**2)
            total += n * lum * (2 * covariance + 7.65**2) / (variance + 7.65**2)
    result = controls.quality((w, h, ref), got)
    if result["sse"] != sse or not math.isclose(
        result["ssim"], total / (w * h), abs_tol=1e-12
    ):
        raise ValueError((w, h, result, sse, total / (w * h)))


def main():
    rng = random.Random(984151)
    for w in (1, 7, 8, 9, 16, 17, 43):
        for h in (1, 2, 7, 8, 9, 16, 25):
            n = 4 * w * h
            a = rng.randbytes(n)
            compare(w, h, a, a)
            compare(w, h, a, rng.randbytes(n))
            compare(w, h, b"\xff" * n, b"\x00" * n)
    for name, img, data in inputs.cases("wpd", 1):
        ref = controls.decode(controls.REF, img, data)
        for t in (0, 1, 2, 8):
            for lib, mode in (
                (controls.tuned, 0),
                (controls.stock, 2),
                (controls.HEAD, 0),
            ):
                actual = controls.decode(controls.Codec(lib, mode, t), img, data)
                if ref != actual:
                    raise ValueError((name, t, lib))
    print("147 metric checks and 132 RGBA comparisons passed")


if __name__ == "__main__":
    main()
