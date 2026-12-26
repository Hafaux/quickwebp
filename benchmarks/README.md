# Benchmark QuickWebP

## Against libwebp

[compare_libwebp.c](compare_libwebp.c) loads two libraries with the libwebp interface and runs both on the same pixels with one thread. It needs shared builds of [QuickWebP](../docs/build.md) and [libwebp 1.6.0](https://github.com/webmproject/libwebp/tree/v1.6.0), both as Release, and works on macOS and Linux.

```sh
for f in images/*.png; do build/bin/quickwebp encode --lossless "$f" "${f%.png}.webp"; done
cc -O2 -Iinclude benchmarks/compare_libwebp.c -o compare_libwebp -lm
./compare_libwebp build/lib/libwebp.dylib /path/to/original/libwebp.dylib images/*.webp
```

Use `.so` on Linux. Kodak photos on an Apple M6, QuickWebP / libwebp.

| Setting | Encode ms | Decode ms | Size | PSNR dB | SSIM dB |
| --- | ---: | ---: | ---: | ---: | ---: |
| Lossy q75 m0 | 25.1 / 109.6 | 32.4 / 48.9 | −4.7% | 36.31 / 36.31 | 13.08 / 13.08 |
| Lossy q75 m4 | 36.2 / 379.5 | 32.8 / 46.8 | −1.5% | 36.30 / 36.19 | 13.09 / 13.23 |
| Lossy q90 m4 | 51.4 / 479.5 | 52.8 / 81.6 | +0.2% | 40.76 / 40.71 | 16.61 / 16.93 |
| Lossless m0 | 20.8 / 423.4 | 34.4 / 103.6 | +2.1% | exact | |
| Lossless m4 | 50.6 / 2838.7 | 45.8 / 93.3 | −1.1% | exact | |
| Lossless m6 | 3845.5 / 4744.2 | 44.7 / 91.6 | −1.8% | exact | |
| Lossless m6 q100 | 3768.9 / 84060.0 | 45.8 / 90.5 | −1.4% | exact | |

Five images with alpha, same machine. By default both libraries may change the RGB of fully transparent pixels, which PSNR then skips.

| Setting | Encode ms | Decode ms | Size | PSNR dB | Size with `--exact` |
| --- | ---: | ---: | ---: | ---: | ---: |
| Lossy q75 m0 | 4.6 / 17.9 | 2.5 / 4.8 | −14.9% | 33.09 / 33.09 | −14.4% |
| Lossy q75 m4 | 8.7 / 77.3 | 2.6 / 4.0 | −0.1% | 32.96 / 33.02 | +7.7% |
| Lossy q90 m4 | 9.2 / 80.5 | 3.1 / 5.0 | +2.0% | 34.38 / 34.23 | +5.7% |
| Lossless m0 | 3.1 / 16.5 | 2.0 / 6.0 | −14.8% | exact | −13.9% |
| Lossless m4 | 13.7 / 377.8 | 2.7 / 4.8 | +4.0% | exact | +3.8% |
| Lossless m6 | 238.3 / 789.5 | 2.9 / 4.9 | −0.9% | exact | −3.0% |

Size by kind of image, relative to libwebp, with the defaults of both.

| Images | Lossy q75 m0 | Lossy q75 m4 | Lossy q90 m4 | Lossless m0 | Lossless m4 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 24 Kodak photos | −4.7% | −1.5% | +0.2% | +2.1% | −1.1% |
| 30 mixed images from scikit-image | −3.1% | −0.7% | +0.2% | −5.7% | −1.5% |
| 37 cutouts (`pngimg`) | −11.8% | +1.5% | +4.0% | −12.5% | −2.2% |
| 13 web pages (`screenshot_web`) | −3.1% | **+6.5%** | **+6.0%** | −34.2% | +3.3% |
| 35 icons (`icon_512`) | −42.4% | +1.7% | +2.4% | −35.0% | **+5.6%** |

The last three are from the [QOI benchmark suite](https://qoiformat.org/benchmark/): every fifth cutout, every sixth icon and all pages that fit in 16383 pixels, by name.

Lossless graphics get a slower search than photos, so the speedup depends on the image. Method 4 leaves out its slowest part where that would save little, and may make graphics up to about 10% larger than libwebp for speed. Encode ms, QuickWebP / libwebp:

| Images | m0 | Speedup | m4 | Speedup | m6 | Speedup | Size at m6 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| scikit-image | 12 / 190 | 16× | 46 / 991 | 21× | 1665 / 3698 | 2.2× | −1.6% |
| Cutouts | 187 / 2027 | 11× | 345 / 13985 | 40× | 19633 / 20223 | 1.0× | −4.6% |
| Web pages | 238 / 1193 | 5.0× | 664 / 12002 | 18× | 11435 / 14217 | 1.2× | −6.5% |
| Icons | 31 / 159 | 5.0× | 204 / 1912 | 9.4× | 2317 / 9464 | 4.1× | −7.0% |

At method 6 with quality 100, where libwebp searches longest, icons are 2.7% smaller and take 2.3 s instead of 28.8 s.

These totals hide single images. At method 4, eight of the 35 icons were more than 10% larger, the worst 24%, and so was one cutout with 13%. In generated drawings, method 0 was from 80% smaller (a plain gradient) to 91% larger (a page of text). At method 4 a sheet of small sprites was 24% larger, a page of text 32% and a radial gradient 84%. At method 6 with quality 100 a dithered image with 200 colors was 30% larger and a soft shadow 19%. Lossy files with soft alpha masks were up to 27% larger at method 4. [efficiency.c](../tests/libwebp/efficiency.c) has some of these drawings.

Methods are not equal work: QuickWebP has two lossy and three lossless efforts behind the seven [methods](../docs/libwebp.md). By PSNR and SSIM, method 4 compares like this. Higher is better, and SSIM is the mean that libwebp's own `WebPPictureDistortion` gives.

| Images | q75 PSNR dB | q75 SSIM dB | q90 PSNR dB | q90 SSIM dB |
| --- | ---: | ---: | ---: | ---: |
| Kodak | 36.30 / 36.19 | **13.09 / 13.23** | 40.76 / 40.71 | **16.61 / 16.93** |
| scikit-image | 37.56 / 37.44 | 19.71 / 19.41 | 41.48 / 41.47 | **23.47 / 23.63** |
| Cutouts | 35.64 / 35.34 | 18.03 / 17.76 | 37.90 / 37.67 | 20.91 / 20.77 |
| Web pages | 39.27 / 38.73 | 21.00 / 20.43 | 41.16 / 40.97 | 23.53 / 23.32 |
| Icons | 40.81 / 39.86 | 21.42 / 20.68 | 43.47 / 42.92 | 24.11 / 23.84 |

Photos have the lower SSIM from about quality 70 up, because libwebp spends more bits on smooth areas. Neither measure replaces looking at your own images.
