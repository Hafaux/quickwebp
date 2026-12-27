"""Check the buffer contract, options and decoder limits without image files."""

import array
import inspect
import tracemalloc
import unittest
from concurrent.futures import ThreadPoolExecutor

import quickwebp as qw

W, H = 65, 53
N = W * H
RGBA = bytes((x * (x >> 4) + 71 * x) & 255 for x in range(N * 4))
SETTINGS = [(True, 0), (True, 1), (True, 2), (False, 0), (False, 1)]


class Buffers(unittest.TestCase):
    def setUp(self):
        self.codec = qw.Codec()
        self.addCleanup(self.codec.close)
        self.data = self.codec.encode(RGBA, W, H, lossless=True)

    def test_one_shot_signatures(self):
        for name in ("encode", "decode", "encode_animation", "decode_animation"):
            method = inspect.signature(getattr(qw.Codec, name))
            params = list(method.parameters.values())[1:]
            self.assertEqual(
                inspect.signature(getattr(qw, name)), method.replace(parameters=params)
            )

    def test_default_effort(self):
        for lossless in (False, True):
            expected = qw.encode(RGBA, W, H, lossless=lossless, effort=1)
            self.assertEqual(self.codec.encode(RGBA, W, H, lossless=lossless), expected)
            output = bytearray(len(expected))
            self.codec.encode_into(RGBA, W, H, output, lossless=lossless)
            self.assertEqual(output, expected)

    def test_one_shot(self):
        image = memoryview(RGBA).cast("B", [H, W, 4])
        for encode in (qw.encode, self.codec.encode):
            self.assertEqual(encode(image, lossless=True), self.data)
            self.assertEqual(encode(RGBA, W, H, lossless=True), self.data)
            with self.assertRaises(TypeError):
                encode(RGBA, W)
            for bad in (
                RGBA,
                image[::2],
                memoryview(RGBA).cast("b", [H, W, 4]),
                memoryview(bytes(6)).cast("B", [1, 2, 3]),
            ):
                with self.assertRaises(ValueError):
                    encode(bad)
        with ThreadPoolExecutor(2) as pool:
            self.assertEqual(
                list(pool.map(qw.decode, [self.data] * 4)), [(W, H, RGBA)] * 4
            )
        with self.assertRaises(qw.WebPError) as error:
            qw.decode(b"invalid")
        self.assertEqual(error.exception.code, 3)
        with self.assertRaises(qw.WebPError) as error:
            qw.decode(self.data, max_pixels=N - 1)
        self.assertEqual(error.exception.code, 5)

    def test_animation(self):
        changed = bytearray(RGBA)
        changed[41:44] = b"\x80\x01\x00"
        frames = [(RGBA, 0), (changed, 21), (changed, 131)]
        data = self.codec.encode_animation(
            iter(frames), W, H, lossless=True, loop_count=7, bgcolor=0xFF223344
        )
        result = self.codec.decode_animation(memoryview(data))
        self.assertEqual(result, (W, H, 7, 0xFF223344, frames))
        self.assertEqual(qw.decode_animation(data), result)
        self.assertEqual(
            qw.encode_animation(
                frames, W, H, lossless=True, effort=1, loop_count=7, bgcolor=0xFF223344
            ),
            data,
        )
        lossy = self.codec.decode_animation(self.codec.encode_animation(frames, W, H))
        for (rgba, duration), (original, ms) in zip(lossy.frames, frames, strict=True):
            self.assertEqual((rgba[3::4], duration), (original[3::4], ms))
        for settings in (
            dict(max_frames=2),
            dict(max_total_pixels=3 * N - 1),
            dict(max_pixels=N - 1),
        ):
            with self.assertRaises(ValueError):
                self.codec.decode_animation(data, **settings)
        for bad in ([], [(RGBA, -1)], [(RGBA, 1 << 24)], [(RGBA[:-1], 1)]):
            with self.assertRaises(ValueError):
                self.codec.encode_animation(bad, W, H)
        with self.assertRaises(ValueError):
            self.codec.decode_animation(data[:-1])

    def test_encode_into(self):
        for lossless, effort in SETTINGS:
            options = dict(lossless=lossless, effort=effort)
            if not lossless and effort == 0:
                options["alpha_lut"] = bytes(reversed(range(256)))
            if not lossless and effort == 1:
                options["alpha_levels"] = 17
            with self.subTest(lossless=lossless, effort=effort):
                expected = self.codec.encode(RGBA, W, H, **options)
                size = len(expected)
                for capacity in (0, size - 1, size, size + 8):
                    src = bytearray(RGBA)
                    dst = bytearray(b"!" * (capacity + 4))
                    with memoryview(dst)[3:-1] as slot:
                        if capacity < size:
                            with self.assertRaises(qw.OutputTooSmall) as exc:
                                self.codec.encode_into(src, W, H, slot, **options)
                            self.assertEqual(exc.exception.required, size)
                            self.assertEqual(dst, b"!" * (capacity + 4))
                        else:
                            n = self.codec.encode_into(src, W, H, slot, **options)
                            self.assertEqual(n, size)
                            self.assertEqual(
                                dst, b"!!!" + expected + b"!" * (capacity - n + 1)
                            )
                    self.assertEqual(src, RGBA)
                    src.clear()
                    dst.clear()
                    if not lossless:
                        exact = self.codec.encode(
                            RGBA, W, H, lossless=lossless, effort=effort
                        )
                        self.assertEqual(self.codec.decode(exact)[2][3::4], RGBA[3::4])

    def test_encode_destinations(self):
        for bad in (
            None,
            b"readonly",
            memoryview(bytearray(8))[::2],
            array.array("H", [0]),
        ):
            with self.assertRaises(TypeError):
                self.codec.encode_into(RGBA, W, H, bad)
        buf = bytearray(RGBA) + bytearray(len(self.data))
        with memoryview(buf) as view:
            src = view[: len(RGBA)]
            for a, b in ((src, view[len(RGBA) - 1 :]), (src, view[:1])):
                with self.assertRaisesRegex(ValueError, "overlap"):
                    self.codec.encode_into(a, W, H, b)
            self.assertEqual(
                self.codec.encode_into(src, W, H, view[len(RGBA) :], lossless=True),
                len(self.data),
            )
        self.assertEqual(buf, RGBA + self.data)
        small = bytearray(3)
        try:
            self.codec.encode_into(RGBA, W, H, small)
        except qw.OutputTooSmall:
            small.clear()  # Even a live traceback must release the buffer.
        else:
            self.fail("Short destination was accepted")

    def test_slices_padding_and_reencode(self):
        for lossless, effort in SETTINGS:
            with self.subTest(lossless=lossless, effort=effort):
                data = self.codec.encode(RGBA, W, H, lossless=lossless, effort=effort)
                raw = bytearray(b"_" + RGBA + b"__")
                sliced = memoryview(raw)[1:-2].cast("B", (H, W, 4))
                for source in (sliced, sliced.toreadonly()):
                    self.assertEqual(
                        self.codec.encode(
                            source, W, H, lossless=lossless, effort=effort
                        ),
                        data,
                    )
                w, h, rgba = self.codec.decode(bytearray(data))
                self.assertEqual((w, h), (W, H))
                self.assertEqual(rgba[3::4], RGBA[3::4])
                if lossless:
                    self.assertEqual(rgba, RGBA)
                self.assertEqual(
                    self.codec.decode(self.codec.encode(rgba, w, h, lossless=True))[2],
                    rgba,
                )
                readonly = memoryview(b"xx" + data + b"x")[2:-1]
                storage = bytearray(b"_" * (len(RGBA) + 10))
                out = memoryview(storage)[3:]
                self.assertEqual(self.codec.decode_into(readonly, out), (W, H))
                self.assertEqual(storage, b"___" + rgba + b"_______")

    def test_numpy(self):
        try:
            import numpy as np
        except ImportError:
            self.skipTest("NumPy is optional")
        a = np.frombuffer(RGBA, dtype=np.uint8).reshape((H, W, 4))
        for src in (a, a.copy()):
            self.assertEqual(self.codec.encode(src, W, H, lossless=True), self.data)
        dst = np.empty_like(a)
        self.codec.decode_into(np.frombuffer(self.data, dtype=np.uint8), dst)
        self.assertEqual(dst.tobytes(), RGBA)
        with self.assertRaises(TypeError):
            self.codec.encode(a[:, ::-1], W, H)
        with self.assertRaises(TypeError):
            self.codec.decode_into(self.data, dst[:, ::-1])

    def test_layout(self):
        for bad in (array.array("H", [0] * (N * 2)), memoryview(RGBA * 2)[::2]):
            with self.assertRaises(TypeError):
                self.codec.encode(bad, W, H)
            with self.assertRaises(TypeError):
                self.codec.decode_into(self.data, bad)
            with self.assertRaises(TypeError):
                self.codec.decode(bad)
        with self.assertRaises(TypeError):
            self.codec.decode_into(self.data, memoryview(RGBA))
        with self.assertRaises(TypeError):
            self.codec.decode_into(self.data, None)
        with self.assertRaises(ValueError):
            self.codec.decode_into(self.data, bytearray(len(RGBA) - 1))
        with self.assertRaises(ValueError):
            self.codec.decode(bytearray())
        with self.assertRaises(ValueError):
            self.codec.encode(bytearray(len(RGBA) + 1), W, H)

    def test_aliasing(self):
        shared = bytearray(self.data + bytes(len(RGBA)))
        src = memoryview(shared)[: len(self.data)]
        dst = memoryview(shared)[len(self.data) - 1 :]
        with self.assertRaisesRegex(ValueError, "overlap"):
            self.codec.decode_into(src, dst)
        self.codec.decode_into(src, dst[1:])
        self.assertEqual(dst[1:], RGBA)

    def test_exports_released_on_error(self):
        # Keep the error and traceback alive while resizing the buffers.
        data = bytearray(self.data + bytes(len(RGBA)))
        out = bytearray(len(RGBA))
        with qw.Codec(max_workspace_bytes=1) as tiny:
            for src, dst in ((data, data), (data, out)):
                try:
                    tiny.decode_into(src, dst)
                except ValueError:
                    src.extend(b"a")
                    dst.extend(b"b")
                else:
                    self.fail("overlap or workspace limit expected")
        self.codec.decode_into(data, out)
        data.clear()
        out.clear()

    def test_a_damaged_file_does_not_reserve_its_claimed_size(self):
        file = bytes.fromhex("5249464614000000574542505650384c080000002f87d3e104ffffff")
        tracemalloc.start()
        try:
            with self.assertRaises(qw.WebPError) as error:
                self.codec.decode(file)
            self.assertEqual(error.exception.code, 3)
            self.assertLess(tracemalloc.get_traced_memory()[1], 1 << 20)
        finally:
            tracemalloc.stop()

    def test_limits(self):
        for name in ("max_input_bytes", "max_workspace_bytes", "cache_limit"):
            for value in (True, 1.5, None):
                with self.assertRaises(TypeError):
                    qw.Codec(**{name: value})
            for value in (-1, 1 << 64):
                with self.assertRaises(ValueError):
                    qw.Codec(**{name: value})
            if name != "cache_limit":
                with self.assertRaises(ValueError):
                    qw.Codec(**{name: 0})
        with qw.Codec(max_input_bytes=len(self.data), cache_limit=0) as c:
            self.assertEqual(c.decode(self.data, max_pixels=N), (W, H, RGBA))
            with self.assertRaises(ValueError):
                c.decode(self.data, max_pixels=N - 1)
            for buf in (self.data + b"1", bytearray(self.data + b"1")):
                with self.assertRaises(ValueError):
                    c.decode(buf)
            self.assertEqual(c.decode(self.data), (W, H, RGBA))
        with qw.Codec(max_workspace_bytes=1) as c:
            for lossless, effort in SETTINGS:
                data = c.encode(RGBA, W, H, lossless=lossless, effort=effort)
                for method, args in [
                    (c.decode, ()),
                    (c.decode_into, (bytearray(len(RGBA)),)),
                ]:
                    with self.assertRaises(qw.WebPError) as error:
                        method(data, *args)
                    self.assertEqual(error.exception.code, 5)

    def test_alpha_under_tight_budgets(self):
        # The optional VP8 lookup table and parallel ring can each fit by
        # themselves while leaving insufficient room for compressed alpha.
        w, h = 257, 130
        rgba = bytes((17 * i + i * i // 5) & 255 for i in range(w * h * 4))
        for lossless, effort in SETTINGS[-2:]:
            data = self.codec.encode(rgba, w, h, lossless=lossless, effort=effort)
            expected = self.codec.decode(data)
            self.assertEqual(expected[2][3::4], rgba[3::4])
            succeeded = False
            for kib in (96, 128, 300, 360, 460, 512, 688, 768, 1024):
                with self.subTest(lossless=lossless, effort=effort, kib=kib):
                    with qw.Codec(max_workspace_bytes=kib << 10) as c:
                        try:
                            result = c.decode(data)
                        except ValueError as error:
                            self.assertIn("resource limits", str(error))
                            self.assertFalse(succeeded)
                        else:
                            succeeded = True
                            self.assertEqual(result, expected)
                            self.assertEqual(c.decode(data), expected)
            self.assertTrue(succeeded)

    def test_options(self):
        lut = bytes(256)
        with qw.Codec(threads=1) as codec:
            for error, options in (
                (ValueError, dict(quality=-1)),
                (ValueError, dict(quality=101)),
                (ValueError, dict(effort=2)),
                (ValueError, dict(lossless=True, effort=3)),
                (ValueError, dict(lossless=True, alpha_lut=lut)),
                (ValueError, dict(alpha_lut=lut[1:])),
                (ValueError, dict(alpha_lut=lut, alpha_levels=4)),
                (ValueError, dict(alpha_levels=257)),
                (TypeError, dict(alpha_levels=True)),
                (TypeError, dict(alpha_lut=memoryview(bytes(512))[::2])),
                (TypeError, dict(lossless=1)),
                (TypeError, dict(effort=False)),
                (TypeError, dict(quality=50.0)),
            ):
                with self.subTest(options), self.assertRaises(error):
                    codec.encode(b"RGBA", 1, 1, **options)
            with self.assertRaises(ValueError):
                codec.encode(bytes(4 * 16384), 16384, 1)
            file = codec.encode(RGBA, W, H, lossless=True)
            with self.assertRaises(ValueError):
                codec.decode(file, max_pixels=N - 1)
            with ThreadPoolExecutor(1) as pool, self.assertRaises(RuntimeError):
                pool.submit(codec.decode, file).result()
        with self.assertRaises(RuntimeError):
            codec.decode(file)

    def test_declared_payload(self):
        # The following bytes belong to the container, outside the image.
        truncated = bytearray(self.data)
        self.assertEqual(truncated[12:16], b"VP8L")
        truncated[16:20] = (5).to_bytes(4, "little")
        for chunk in (truncated, truncated[12:], self.data[:-1], self.data[:20]):
            with self.assertRaises(ValueError):
                self.codec.decode(chunk)
        self.assertEqual(self.codec.decode(self.data), (W, H, RGBA))


if __name__ == "__main__":
    unittest.main()
