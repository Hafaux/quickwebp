"""Check the quickwebp command-line tool: check_cli.py PATH_TO_QUICKWEBP

Uses only the Python standard library. PNG files are built and read here with
zlib, so the results do not depend on the libpng inside the tool.
"""

import base64
import json
import os
import random
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

TOOL = ""
LOSSLESS = (0, 1, 2)
LOSSY = (0, 1)


def run(*args, stdin=b"", code=0):
    result = subprocess.run(
        [TOOL, *map(str, args)], input=stdin, capture_output=True, timeout=60
    )
    if result.returncode != code:
        raise AssertionError(
            f"{args}: exit {result.returncode}, expected {code}\n"
            + result.stderr.decode(errors="replace")
        )
    return result


def pixels(width, height, seed=1, opaque=False):
    """Mix flat runs, noise and transparent pixels that still have colors."""
    rng = random.Random(seed)
    out = bytearray()
    while len(out) < width * height * 4:
        alpha = 255 if opaque else rng.choice((0, 0, 1, 127, 254, 255))
        out += bytes([*rng.randbytes(3), alpha]) * rng.choice((1, 1, 2, 9))
    return bytes(out[: width * height * 4])


def rgb(rgba):
    return b"".join(rgba[i : i + 3] for i in range(0, len(rgba), 4))


def pam(width, height, depth, tuple_type, data):
    header = (
        f"P7\n# comment\nWIDTH {width}\nHEIGHT {height}\nDEPTH {depth}\n"
        f"MAXVAL 255\nTUPLTYPE {tuple_type}\nENDHDR\n"
    )
    return header.encode() + data


PNG_MAGIC = b"\x89PNG\r\n\x1a\n"
CHANNELS = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}
PASSES = ((0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4))
PASSES += ((0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2))


def png_chunk(tag, data):
    return (
        struct.pack(">I", len(data))
        + tag
        + data
        + struct.pack(">I", zlib.crc32(tag + data))
    )


def make_png(width, height, color, depth, rows, extra=b"", interlace=0):
    ihdr = struct.pack(">IIBBBBB", width, height, depth, color, 0, 0, interlace)
    raw = b"".join(b"\0" + row for row in rows)
    return (
        PNG_MAGIC
        + png_chunk(b"IHDR", ihdr)
        + extra
        + png_chunk(b"IDAT", zlib.compress(raw))
        + png_chunk(b"IEND", b"")
    )


def rgba_png(width, height, data, interlace=False):
    stride = width * 4
    rows = [data[y * stride : (y + 1) * stride] for y in range(height)]
    if interlace:
        rows = [
            b"".join(rows[y][x * 4 : x * 4 + 4] for x in range(x0, width, dx))
            for x0, y0, dx, dy in PASSES
            if x0 < width
            for y in range(y0, height, dy)
        ]
    return make_png(width, height, 6, 8, rows, interlace=int(interlace))


def read_png(data):
    """Decode a non-interlaced RGBA8 PNG."""
    assert data[:8] == PNG_MAGIC
    at, idat, tags = 8, b"", []
    while at < len(data):
        (size,) = struct.unpack_from(">I", data, at)
        tag, body = data[at + 4 : at + 8], data[at + 8 : at + 8 + size]
        assert struct.unpack_from(">I", data, at + 8 + size)[0] == zlib.crc32(
            tag + body
        )
        tags.append(tag)
        if tag == b"IHDR":
            width, height, *kind = struct.unpack(">IIBBBBB", body)
            assert kind == [8, 6, 0, 0, 0]
        elif tag == b"IDAT":
            idat += body
        at += 12 + size
    assert tags[-1] == b"IEND"
    raw, stride, out = zlib.decompress(idat), width * 4, bytearray()
    above = bytearray(stride)
    for y in range(height):
        kind = raw[y * (stride + 1)]
        row = bytearray(raw[y * (stride + 1) + 1 : (y + 1) * (stride + 1)])
        for i in range(stride):
            a, b = row[i - 4] if i >= 4 else 0, above[i]
            c = above[i - 4] if i >= 4 else 0
            nearest = min((a, b, c), key=lambda v: abs(a + b - c - v))
            row[i] = (row[i] + (0, a, b, (a + b) // 2, nearest)[kind]) & 255
        out += row
        above = row
    return width, height, bytes(out)


class CliTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.dir = Path(folder.name)

    def write(self, name, data):
        path = self.dir / name
        path.write_bytes(data)
        return path

    def need_png(self):
        if b"PNG enabled" not in run("--version").stdout:
            self.skipTest("this build has no PNG support")

    def to_rgba(self, data, *args, lossless=True):
        """Send one image through WebP using only pipes."""
        if lossless:
            args = ("--lossless", *args)
        webp = run("encode", *args, "-", "-", stdin=data).stdout
        return run("decode", "-", "-", "--format", "rgba", stdin=webp).stdout

    # Pixels

    def test_lossless_efforts_keep_every_byte(self):
        for width, height in ((1, 1), (3, 2), (1, 97), (131, 67), (640, 481)):
            data = pixels(width, height)
            for effort in LOSSLESS:
                for threads in (0, 1, 16):
                    with self.subTest(
                        size=(width, height), effort=effort, threads=threads
                    ):
                        size = f"{width}x{height}"
                        args = ("--raw", size, "-e", effort, "-t", threads)
                        self.assertEqual(self.to_rgba(data, *args), data)

    def test_lossy_efforts_keep_alpha(self):
        data = pixels(131, 67)
        for effort in LOSSY:
            for quality in (0, 75, 100):
                args = ("--raw", "131x67", "--effort", effort, f"--quality={quality}")
                out = self.to_rgba(data, *args, lossless=False)
                self.assertEqual(out[3::4], data[3::4])
                self.assertNotEqual(out, data)

    def test_available_formats(self):
        help_text = run("--help").stdout
        args = ("--raw", "1x1", "-", "-")
        if b"--lossless" not in help_text:
            rejected = run("encode", "-l", *args, stdin=b"RGBA", code=2)
            self.assertIn(b"disabled", rejected.stderr)
        encoded = run("encode", *args, stdin=b"RGBA").stdout
        self.assertIn(b"VP8 " if b"--quality" in help_text else b"VP8L", encoded)

    def test_defaults(self):
        data = pixels(300, 200)
        sizes = ("--raw", "300x200", "-", "-")

        def encode(*args):
            return run("encode", *args, *sizes, stdin=data).stdout

        self.assertEqual(encode(), encode("-q", 75, "-e", 1, "-t", 0))
        self.assertIn(b"VP8 ", encode("-q", 100))
        self.assertIn(b"VP8L", encode("-l"))
        lossless = run("encode", "-l", *sizes, stdin=data)
        self.assertEqual(lossless.stdout, encode("-l", "-e", 1))
        self.assertEqual(lossless.stderr, b"")
        for flags in (("--lossless", "-q", 100), ("--quality=75", "-l")):
            result = run("encode", *flags, *sizes, stdin=data)
            self.assertEqual(result.stdout, lossless.stdout)
            self.assertIn(b"--quality is ignored with --lossless", result.stderr)
        for effort in LOSSY:
            self.assertEqual(encode("-e", effort), encode("-e", effort, "-q", 75))
            self.assertNotEqual(encode("-e", effort), encode("-e", effort, "-q", 76))

    # Netpbm

    def test_netpbm_input(self):
        data = pixels(5, 3, opaque=True)
        gray = bytes(range(15))
        cases = [
            (pam(5, 3, 4, "RGB_ALPHA", pixels(5, 3)), pixels(5, 3)),
            (pam(5, 3, 3, "RGB", rgb(data)), data),
            (
                pam(5, 3, 2, "GRAYSCALE_ALPHA", bytes(range(30))),
                b"".join(bytes([i, i, i, i + 1]) for i in range(0, 30, 2)),
            ),
            (
                pam(5, 3, 1, "GRAYSCALE", gray),
                b"".join(bytes([i, i, i, 255]) for i in gray),
            ),
            (b"P6 5 # width\n3\n# more\n255\n" + rgb(data), data),
            (b"P5\n5 3\n255\n" + gray, b"".join(bytes([i, i, i, 255]) for i in gray)),
        ]
        for file, expected in cases:
            with self.subTest(header=file[:12]):
                self.assertEqual(self.to_rgba(file), expected)

    def test_netpbm_output(self):
        data = pixels(5, 3)
        webp = run("encode", "--lossless", "--raw", "5x3", "-", "-", stdin=data).stdout
        out = run("decode", "-", "-", "-o", "pam", stdin=webp).stdout
        self.assertEqual(out[-60:], data)
        self.assertEqual(self.to_rgba(out), data)
        # PPM refuses to drop transparency.
        path = self.dir / "a.ppm"
        self.assertIn(
            b"transparency", run("decode", "-", path, stdin=webp, code=1).stderr
        )
        self.assertFalse(path.exists())
        data = pixels(5, 3, opaque=True)
        webp = run("encode", "--lossless", "--raw", "5x3", "-", "-", stdin=data).stdout
        run("decode", "-", path, stdin=webp)
        self.assertEqual(path.read_bytes(), b"P6\n5 3\n255\n" + rgb(data))

    # PNG

    def test_png_round_trip(self):
        self.need_png()
        for width, height in ((1, 1), (131, 67)):
            data = pixels(width, height)
            for interlace in (False, True):
                source = self.write("in.png", rgba_png(width, height, data, interlace))
                webp, back = self.dir / "a.webp", self.dir / "BACK.PNG"
                run("encode", "-l", "-f", source, webp)
                run("decode", "-f", webp, back)
                self.assertEqual(read_png(back.read_bytes()), (width, height, data))

    def test_png_color_types(self):
        self.need_png()
        palette = png_chunk(b"PLTE", bytes([1, 2, 3, 40, 50, 60, 70, 80, 90]))
        gamma = png_chunk(b"gAMA", struct.pack(">I", 100000))
        cases = {
            "palette": (
                make_png(
                    3, 1, 3, 2, [b"\x18"], palette + png_chunk(b"tRNS", b"\0\x80")
                ),
                bytes([1, 2, 3, 0, 40, 50, 60, 128, 70, 80, 90, 255]),
            ),
            "gray1": (
                make_png(2, 1, 0, 1, [b"\x40"]),
                bytes([0, 0, 0, 255, 255, 255, 255, 255]),
            ),
            "gray8 key": (
                make_png(2, 1, 0, 8, [b"\x07\x08"], png_chunk(b"tRNS", b"\0\x07")),
                bytes([7, 7, 7, 0, 8, 8, 8, 255]),
            ),
            "gray alpha": (make_png(1, 1, 4, 8, [b"\x07\0"]), bytes([7, 7, 7, 0])),
            "rgb key": (
                make_png(
                    2, 1, 2, 8, [bytes(range(6))], png_chunk(b"tRNS", b"\0\0\0\1\0\2")
                ),
                bytes([0, 1, 2, 0, 3, 4, 5, 255]),
            ),
            # Stored values are copied. No gamma conversion takes place.
            "gamma": (
                make_png(1, 1, 2, 8, [b"\x10\x20\x30"], gamma),
                b"\x10\x20\x30\xff",
            ),
        }
        for name, (file, expected) in cases.items():
            with self.subTest(name):
                self.assertEqual(self.to_rgba(file), expected)
        deep = make_png(1, 1, 6, 16, [struct.pack(">4H", 0, 257 * 9, 65535, 257 * 77)])
        result = run("encode", "-l", "-", "-", stdin=deep)
        self.assertIn(b"16-bit", result.stderr)
        out = run("decode", "-o", "rgba", "-", "-", stdin=result.stdout).stdout
        self.assertEqual(out, bytes([0, 9, 255, 77]))

    def test_bad_png(self):
        self.need_png()
        good = rgba_png(131, 67, pixels(131, 67))
        flipped = bytearray(good)
        flipped[len(good) // 2] ^= 255
        huge = make_png(16385, 1, 0, 1, [])
        path = self.dir / "a.webp"
        for data in (
            good[:8],
            good[:40],
            good[: len(good) // 2],
            good[:-12],
            flipped,
            huge,
        ):
            self.assertTrue(run("encode", "-", path, stdin=bytes(data), code=1).stderr)
            self.assertFalse(path.exists())

    def test_build_without_png(self):
        if b"PNG enabled" in run("--version").stdout:
            self.skipTest("this build has PNG support")
        source = self.write("a.png", rgba_png(1, 1, b"abcd"))
        out = self.dir / "a.webp"
        self.assertIn(b"no PNG", run("encode", source, out, code=1).stderr)
        self.assertIn(b"no PNG", run("decode", out, self.dir / "b.png", code=2).stderr)

    # Files

    def test_jpeg(self):
        # Six distinct grayscale samples, 3x2.
        jpeg = base64.b64decode(
            b"/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAAEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEBAQEB"
            b"AQEBAQEBAQICAQECAQEBAgICAgICAgICAQICAgICAgICAgL/wAALCAACAAMBAREA/8QAFAAB"
            b"AAAAAAAAAAAAAAAAAAAACv/EABwQAAICAwEBAAAAAAAAAAAAAAEEAwgCBxEGAP/aAAgBAQAA"
            b"PwBFNUaUU0frpqNx6pNZHG2PJLSMNN6F1WwzPIWWuyTTzeUOUuZ4OnIk/f/Z"
        )
        src = self.write("photo.JpEg", jpeg)
        if b"JPEG enabled" not in run("--version").stdout:
            self.assertIn(b"no JPEG support", run(src, code=1).stderr)
            return
        run("encode", "--out-dir", self.dir, src)
        image = src.with_suffix(".webp")
        self.assertIn(b"3x2", run("info", image).stdout)
        run("animate", src, src, "-")
        run("-f", "-p5", src, code=1)
        run("encode", "-", "-", stdin=jpeg[:-10], code=1)
        if b"--lossless" not in run("--help").stdout:
            return

        def marker(n, payload):
            return b"\xff" + bytes([n]) + struct.pack(">H", len(payload) + 2) + payload

        profile = marker(0xE2, b"ICC_PROFILE\0\1\1test")
        note = run("encode", "-", "-", stdin=jpeg[:2] + profile + jpeg[2:])
        self.assertIn(b"profile", note.stderr)
        reference = self.to_rgba(jpeg)
        self.assertEqual(reference[3::4], b"\xff" * 6)
        orderings = [
            "012345",
            "210543",
            "543210",
            "345012",
            "031425",
            "304152",
            "524130",
            "251403",
        ]
        for orientation, order in enumerate(orderings, 1):
            endian, tag = ("<", b"II") if orientation % 2 else (">", b"MM")
            tiff = tag + struct.pack(
                endian + "HIHHHIHHI", 42, 8, 1, 274, 3, 1, orientation, 0, 0
            )
            exif = marker(0xE1, b"Exif\0\0" + tiff)
            src.write_bytes(jpeg[:2] + exif + jpeg[2:])
            run("-l", "-f", src)
            expected_size = b"2x3" if orientation >= 5 else b"3x2"
            self.assertIn(expected_size, run("info", image).stdout)
            result = run("decode", "-o", "rgba", image, "-").stdout
            self.assertEqual(
                result, b"".join(reference[i * 4 : i * 4 + 4] for i in map(int, order))
            )

    def test_json(self):
        path = self.dir / ("é.webp" if os.name == "nt" else 'é"\n\\.webp')
        run("encode", "-r1x1", "-", path, stdin=b"rgb\0")
        bad = self.write("bad.webp", b"broken")
        missing = self.dir / "missing.webp"
        result = run("info", "--json", bad, path, missing, code=1)
        records = json.loads(result.stdout)
        self.assertEqual(
            [x["path"] for x in records], list(map(str, (bad, path, missing)))
        )
        self.assertEqual(records[0]["error"], "invalid_data")
        self.assertEqual(records[2]["error"], "io")
        still = records[1]
        self.assertTrue(still["alpha"])
        self.assertFalse(still["animated"])
        self.assertEqual(still["bytes"], path.stat().st_size)
        self.assertEqual((still["width"], still["height"]), (1, 1))
        self.assertEqual(json.loads(run("info", "--json", path).stdout), [still])
        if os.name != "nt":
            raw = os.fsdecode(b"\xff.webp")
            result = run("info", "--json", raw, code=1)
            self.assertEqual(json.loads(result.stdout)[0]["path"], "\ufffd.webp")

    def test_shortcuts(self):
        image = b"P5\n2 1\n255\n\x12\x34"
        src = self.write(".my.photo.PgM", image)
        webp = src.with_suffix(".webp")
        run("-q85", src)
        self.assertEqual(webp.read_bytes(), run("encode", "-q", 85, src, "-").stdout)
        run("encode", "-f", "--", src)
        run("decode", webp, "-opam")
        self.assertTrue(src.with_suffix(".pam").read_bytes().startswith(b"P7"))
        if b"PNG enabled" in run("--version").stdout:
            run(webp)
            self.assertEqual(read_png(src.with_suffix(".png").read_bytes())[:2], (2, 1))
        else:
            self.assertIn(b"pam", run(webp, code=2).stderr)
        for args in [
            (src, webp),
            ("-q85", webp),
            (".png",),
            ("encode", "-r1x1", src),
            ("decode", "-o", "rgba", webp),
            ("-lf", src),
        ]:
            run(*args, code=2)
        self.assertIn(b"last", run("encode", src, "-o", webp, code=2).stderr)

    def test_batch(self):
        image = b"P5\n1 1\n255\nX"
        a = self.write("a.pgm", image)
        b = self.write("цвет.PGM", image)
        out = self.dir / "out"
        out.mkdir()
        batch = ("encode", "--out-dir", out)
        for arg in ["A.ppm", "-", "clip.webp", "raw.rgba"]:
            run(*batch, "-f", a, b, arg, code=2)
            self.assertEqual(list(out.iterdir()), [])
        run("encode", "--out-dir", out / "missing", a, code=2)
        run("animate", "--out-dir", out, a, b, code=2)
        run("--out-dir", out, a, code=2)
        for cmd in ["encode", "animate"]:
            self.assertIn(b".webp", run(cmd, "-f", a, b, code=1).stderr)
            self.assertEqual(b.read_bytes(), image)
        old = self.write("out/a.webp", b"keep")
        run(*batch, a, "missing.pgm", b, code=1)
        self.assertEqual(old.read_bytes(), b"keep")
        self.assertTrue((out / "цвет.webp").read_bytes().startswith(b"RIFF"))
        run(*batch, "-f", a)
        self.assertTrue(old.read_bytes().startswith(b"RIFF"))
        if os.name != "nt":
            old.unlink()
            old.symlink_to(b)
            run(*batch, "-f", a, code=1)
            self.assertTrue(old.is_symlink())
            self.assertEqual(b.read_bytes(), image)

    def test_existing_files_need_force(self):
        data = pixels(5, 3)
        source = self.write("a.rgba", data)
        target = self.write("a.webp", b"keep")
        args = ("encode", "--lossless", "--raw", "5x3", source, target)
        self.assertIn(b"--force", run(*args, code=1).stderr)
        self.assertEqual(target.read_bytes(), b"keep")
        run(*args, "--force")
        self.assertEqual(target.read_bytes()[:4], b"RIFF")
        self.assertIn(b"--force", run("decode", target, source, code=1).stderr)
        self.assertEqual(
            sorted(p.name for p in self.dir.iterdir()), ["a.rgba", "a.webp"]
        )

    def test_unicode_paths(self):
        data = pixels(3, 5)
        source = self.write("проба 🖌.rgba", data)
        compressed = self.dir / "緑の葉.webp"
        output = self.dir / "κουτί.rgba"
        run("encode", "--lossless", "--raw", "3x5", source, compressed)
        run("encode", "--lossless", "--raw", "3x5", source, compressed, "--force")
        self.assertIn(b"3x5", run("info", compressed).stdout)
        run("decode", compressed, output)
        self.assertEqual(output.read_bytes(), data)

    def test_failed_force_keeps_old_file(self):
        target = self.write("a.webp", b"keep")
        run("encode", "-f", "-", target, stdin=b"not an image", code=1)
        self.assertEqual(target.read_bytes(), b"keep")

    @unittest.skipIf(os.name == "nt", "POSIX file semantics")
    def test_posix_files(self):
        source = self.write("a.rgba", b"abcd")
        target = self.write("a.webp", b"old")
        target.chmod(0o640)
        link = self.dir / "link.webp"
        link.symlink_to(target)
        encode = ("encode", "-r", "1x1", source)
        self.assertIn(b"--force", run(*encode, link, code=1).stderr)
        run(*encode, "-f", link)
        self.assertTrue(link.is_symlink())
        self.assertEqual(target.read_bytes()[:4], b"RIFF")
        self.assertEqual(target.stat().st_mode & 0o777, 0o640)
        # Devices are written, not replaced.
        run(*encode, "-f", "/dev/null")
        self.assertFalse(Path("/dev/null").is_file())
        self.assertIn(b"directory", run(*encode, "-f", self.dir, code=1).stderr)
        self.assertIn(b"directory", run("info", self.dir, code=1).stderr)
        # Writing to a closed or full stdout must not look like success.
        for command in (f"encode -r 1x1 '{source}' -", "--help", f"info '{target}'"):
            subprocess.run(
                [
                    "/bin/sh",
                    "-c",
                    f'"$0" {command} >&- 2>/dev/null && exit 9; exit 0',
                    TOOL,
                ],
                check=True,
            )
            if Path("/dev/full").exists():
                with open("/dev/full", "wb") as full:
                    shell = f'"$0" {command} 2>/dev/null'
                    code = subprocess.run(["/bin/sh", "-c", shell, TOOL], stdout=full)
                    self.assertEqual(code.returncode, 1)

    @unittest.skipIf(os.name == "nt", "needs RLIMIT_FSIZE")
    def test_partial_writes_are_removed(self):
        import resource
        import signal

        def limit():
            signal.signal(signal.SIGXFSZ, signal.SIG_IGN)
            resource.setrlimit(resource.RLIMIT_FSIZE, (4096, 4096))

        source = self.write("a.rgba", pixels(100, 100))
        old = self.write("old.webp", b"keep")
        for target, flags in ((self.dir / "new.webp", []), (old, ["-f"])):
            result = subprocess.run(
                [TOOL, "encode", "-r", "100x100", *flags, source, target],
                preexec_fn=limit,
                capture_output=True,
            )
            self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(old.read_bytes(), b"keep")
        self.assertEqual(
            sorted(p.name for p in self.dir.iterdir()), ["a.rgba", "old.webp"]
        )

    def test_names(self):
        self.write("-odd", b"abcd")
        result = subprocess.run(
            [TOOL, "encode", "-r", "1x1", "--", "-odd", "é b.webp"], cwd=self.dir
        )
        self.assertEqual(result.returncode, 0)
        missing = self.dir / "no" / "a.webp"
        run("encode", "-r", "1x1", "-", missing, stdin=b"abcd", code=1)
        run("info", self.dir / "missing.webp", code=1)

    # Arguments and limits

    def test_usage_errors(self):
        good = ("encode", "-r", "1x1", "-", "-")
        run(*good, stdin=b"abcd")
        cases = [
            (),
            ("bogus",),
            ("info",),
            ("info", "--force", "a"),
            ("encode",),
            ("encode", "a"),
            ("encode", "a", "b", "c"),
            ("encode", "--bogus", "a", "b"),
            ("encode", "--format", "pam", "a", "b"),
            ("encode", "--force=1", "a", "b"),
            ("encode", "a", "b", "--effort"),
            ("encode", "-e", "fast", "a", "b"),
            ("encode", "--effort=2", "a", "b"),
            ("encode", "--lossless", "-e", "3", "a", "b"),
            ("decode", "-q", "80", "a", "b.pam"),
            ("decode", "a", "b"),
            ("decode", "a", "b.jpg"),
            ("decode", "a", "-"),
            ("decode", "-o", "gif", "a", "-"),
        ]
        for value in ("", "-1", "+1", " 1", "1 ", "1.5", "0x1", "1e1", "9" * 40):
            cases.append(("encode", "-q", value, "a", "b"))
            cases.append((*good, "-t", value))
            cases.append((*good, "-p", value))
            cases.append(("encode", "-r", value + "x1", "a", "b"))
            cases.append(("encode", "-r", "1x" + value, "a", "b"))
        cases += [
            ("encode", "-q", "101", "a", "b"),
            (*good, "-t", "17"),
            (*good, "-p", "0"),
            (*good, "-p", str(16384 * 16384 + 1)),
            (*good, "-r", "0x1"),
            (*good, "-r", "16385x1"),
            (*good, "-r", "1x1x1"),
        ]
        for args in cases:
            with self.subTest(args=args):
                result = run(*args, code=2)
                self.assertIn(b"--help", result.stderr)
                self.assertEqual(result.stdout, b"")

    def test_help(self):
        for args in (
            ["--help"],
            ["help"],
            ["-h"],
            ["encode", "--help"],
            ["info", "-h"],
            ["-v", "--help"],
        ):
            self.assertIn(b"Usage:", run(*args).stdout)
        self.assertTrue(run("--version").stdout.startswith(b"quickwebp "))

    def test_pixel_limits(self):
        data = pixels(100, 100)
        webp = run("encode", "-r", "100x100", "-", "-", stdin=data).stdout
        inputs = [
            ("encode", ("-r", "100x100"), data),
            ("encode", (), pam(100, 100, 4, "RGB_ALPHA", data)),
            ("decode", ("-o", "pam"), webp),
        ]
        if b"PNG enabled" in run("--version").stdout:
            inputs.append(("encode", (), rgba_png(100, 100, data)))
        for command, args, file in inputs:
            run(command, *args, "-p", 10000, "-", "-", stdin=file)
            result = run(command, *args, "-p", 9999, "-", "-", stdin=file, code=1)
            self.assertIn(b"--max-pixels", result.stderr)
        # A tiny file that declares 16384x16384 pixels.
        bomb = struct.pack("<4sI4s4sI", b"RIFF", 24, b"WEBP", b"VP8L", 11)
        bomb += b"\x2f" + struct.pack("<I", 16383 | 16383 << 14) + bytes(7)
        result = run("decode", "-o", "pam", "-", "-", stdin=bomb, code=1)
        self.assertIn(b"--max-pixels", result.stderr)
        self.assertIn(b"16384x16384, lossless", run("info", "-", stdin=bomb).stdout)
        # Its headers are damaged, too, which shows before 1 GiB is reserved for its pixels.
        limits = {}
        if sys.platform == "linux":
            import resource

            limit = (1 << 29, 1 << 29)
            limits["preexec_fn"] = lambda: resource.setrlimit(resource.RLIMIT_AS, limit)
        for file, code, message in ((webp, 0, b""), (bomb, 1, b"damaged")):
            command = [TOOL, "decode", "-p", str(1 << 28), "-o", "pam", "-", "-"]
            result = subprocess.run(command, input=file, capture_output=True, **limits)
            if file == webp and result.returncode:
                break  # Sanitizers reserve more than that.
            self.assertEqual(result.returncode, code)
            self.assertIn(message, result.stderr)

    def test_raised_pixel_limit(self):
        """The codec has its own default limit, which has to be raised as well."""
        size, data = "8192x4097", bytes(range(256)) * (8192 * 4097 // 64)
        self.assertIn(
            b"--max-pixels", run("encode", "-r", size, "-", "-", code=1).stderr
        )
        limit = ("-p", 40_000_000)
        for flags in [("--lossless",), ()]:
            args = ("encode", *limit, *flags, "-r", size, "-", "-")
            webp = run(*args, stdin=data).stdout
            run("decode", "-o", "rgba", "-", "-", stdin=webp, code=1)
            out = run("decode", *limit, "-o", "rgba", "-", "-", stdin=webp).stdout
            self.assertEqual(len(out), len(data))
            self.assertEqual(out[3::4], data[3::4])
            self.assertEqual(out == data, bool(flags))

    def test_dimension_limits(self):
        for width, height in ((16384, 1), (1, 16384)):
            data = pixels(width, height)
            size = f"{width}x{height}"
            self.assertEqual(self.to_rgba(data, "-r", size), data)
            for effort in LOSSY:
                args = ("encode", "-e", effort, "-r", size, "-", "-")
                self.assertIn(b"16383", run(*args, stdin=data, code=1).stderr)
        data = pixels(16383, 1)
        for effort in LOSSY:
            out = self.to_rgba(data, "-r", "16383x1", "-e", effort, lossless=False)
            self.assertEqual(out[3::4], data[3::4])

    def test_bad_images(self):
        data = pixels(5, 3)
        good = pam(5, 3, 4, "RGB_ALPHA", data)
        cases = [
            b"",
            b"P",
            b"P7\n",
            b"hello, world",
            good[:-1],
            good + b"\0",
            good[:30],
            good.replace(b"MAXVAL 255", b"MAXVAL 65535"),
            good.replace(b"WIDTH 5", b"WIDTH -5"),
            good.replace(b"WIDTH 5", b"WIDTH 99999999999999999999"),
            good.replace(b"WIDTH 5", b"WIDTH 4294967295"),
            good.replace(b"WIDTH 5", b"WIDTH 0"),
            good.replace(b"WIDTH 5", b"WIDTH 5\nWIDTH 5"),
            good.replace(b"WIDTH 5\n", b""),
            good.replace(b"DEPTH 4", b"DEPTH 5"),
            good.replace(b"RGB_ALPHA", b"CMYK"),
            b"P6\n5 3 65535\n" + bytes(90),
            b"P6\n5 3 255",
            b"P65 3 255\n" + bytes(45),
            b"P6\n5",
            run("encode", "-", "-", stdin=good).stdout,
        ]
        path = self.dir / "a.webp"
        for case in cases:
            with self.subTest(case=case[:80]):
                self.assertTrue(run("encode", "-", path, stdin=case, code=1).stderr)
                self.assertFalse(path.exists())
        for size in (0, 59, 61):
            file = (data + b"\0")[:size]
            run("encode", "-r", "5x3", "-", path, stdin=file, code=1)

    def test_bad_webp(self):
        webp = run("encode", "-r", "131x67", "-", "-", stdin=pixels(131, 67)).stdout
        animated = struct.pack("<4sI4s4sI", b"RIFF", 30, b"WEBP", b"VP8X", 10)
        animated += b"\x02" + bytes(9) + b"ANIM" + bytes(4)
        for case in (b"", b"RIFF", webp[:20], webp[:-9], PNG_MAGIC, animated):
            path = self.dir / "a.pam"
            run("decode", "-", path, stdin=case, code=1)
            self.assertFalse(path.exists())
        self.assertTrue(run("info", "-", stdin=animated, code=1).stderr)

    def test_mixed_animation_json(self):
        def chunk(name, body):
            return name + struct.pack("<I", len(body)) + body + bytes(len(body) % 2)

        # The first frame is opaque and lossy. Only the second has alpha.
        frames = []
        for flags, rgba in [((), b"rgb\xff"), (("-l",), b"rgb\0")]:
            still = run("encode", *flags, "-r1x1", "-", "-", stdin=rgba).stdout
            header = bytes(12) + bytes([10, 0, 0, 2])
            frames.append(chunk(b"ANMF", header + still[12:]))
        vp8x = chunk(b"VP8X", b"\x12" + bytes(9))
        anim = chunk(b"ANIM", bytes(6))
        clip = chunk(b"RIFF", b"WEBP" + vp8x + anim + b"".join(frames))
        (record,) = json.loads(run("info", "--json", "-", stdin=clip).stdout)
        self.assertEqual(record["compression"], "mixed")
        self.assertTrue(record["alpha"])
        self.assertEqual(record["duration_ms"], 20)

    def test_animation(self):
        a = pixels(19, 17)
        b = a[:-4] + bytes([16, 32, 48, 0])
        first = self.write("first.rgba", a)
        second = self.write("second.rgba", b)
        args = ["animate", "-l", "-r", "19x17", "--loop", 3, "--duration"]
        inputs = (*args, "10,20,50", first, second, second, "-")
        file = run(*inputs).stdout
        self.assertEqual(file, run(*inputs, "-e1").stdout)
        summary = run("info", "-", stdin=file).stdout
        self.assertIn(b"3 frames, 80 ms, loop count 3", summary)
        self.assertIn(b"50 ms", summary)
        (record,) = json.loads(run("info", "--json", "-", stdin=file).stdout)
        self.assertTrue(record["animated"] and record["alpha"])
        self.assertEqual(record["compression"], "lossless")
        self.assertEqual(record["frame_count"], 3)
        self.assertEqual(record["loop_count"], 3)
        self.assertEqual(record["duration_ms"], 80)
        for n, expected in enumerate((a, b, b), 1):
            decoded = run("decode", "--frame", n, "-o", "rgba", "-", "-", stdin=file)
            self.assertEqual(decoded.stdout, expected)
        run("decode", "--frame", 4, "-o", "rgba", "-", "-", stdin=file, code=1)
        run(*args, "10,20,30", first, second, "-", code=2)
        run(*args, "0", first, second, "--loop", 65536, "-", code=2)
        still = self.dir / "still.webp"
        run("encode", "-l", "-r", "19x17", first, still)
        clip = run("animate", "-l", "-q", 80, still, still, "-")
        self.assertIn(b"ignored", clip.stderr)
        decoded = run("decode", "-n", 2, "-o", "rgba", "-", "-", stdin=clip.stdout)
        self.assertEqual(decoded.stdout, a)

    def test_long_animation(self):
        """The CLI holds one canvas at a time and has no limit on their sum."""
        w, h = 2000, 2000
        first = self.write("first.rgba", bytes(w * h * 4))
        clip = self.dir / "clip.webp"
        frames = [first] * 65  # 260 million pixels
        run("animate", "-l", "-r", f"{w}x{h}", *frames, clip)
        self.assertIn(b"65 frames", run("info", clip).stdout)
        out = run("decode", "-n", 2, "-o", "rgba", clip, "-").stdout
        self.assertEqual(out, bytes(w * h * 4))

    def test_info(self):
        data = pixels(131, 67)
        opaque = pixels(131, 67, opaque=True)
        for kind, flags in [("lossless", ("--lossless",)), ("lossy", ())]:
            for file, alpha in ((data, "alpha"), (opaque, "opaque")):
                path = self.dir / "a.webp"
                args = ("-f", "-r", "131x67", *flags, "-v", "-", path)
                summary = run("encode", *args, stdin=file).stderr.decode()
                size = path.stat().st_size
                self.assertIn(f"131x67, {kind}, {size} bytes", summary)
                expected = f"{path}: 131x67, {kind}, {alpha}, {size} bytes"
                self.assertEqual(run("info", path).stdout.decode().rstrip(), expected)
        # One bad file does not stop the others.
        bad = self.write("bad.webp", b"nope")
        result = run("info", bad, path, code=1)
        self.assertEqual(result.stdout.decode().rstrip(), expected)
        self.assertIn(b"bad.webp", result.stderr)


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    TOOL = str(Path(sys.argv.pop(1)).resolve())
    unittest.main()
