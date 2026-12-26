# Benchmark QuickWebP

## Against libwebp

Build [QuickWebP](../docs/build.md) and [libwebp 1.6.0](https://github.com/webmproject/libwebp/tree/v1.6.0)
as shared libraries in Release mode. From the repository root, try the five
[test images](../tests/libwebp/images/README.md) first. On Linux, replace
`.dylib` with `.so` and add `-ldl` to the compiler command.

```sh
cc -O2 -Iinclude benchmarks/compare_libwebp.c -o build/compare_libwebp -lm
build/compare_libwebp build/lib/libwebp.dylib /path/to/original/libwebp.dylib tests/libwebp/images/*.webp
```

For your own images, pass lossless WebP files in place of the test images.
With a PNG-enabled CLI you can convert a file with
`build/bin/quickwebp encode --lossless photo.png photo.webp`.

## How to read the results

[The benchmark](compare_libwebp.c) gives both encoders the same RGBA pixels
and both decoders the same files encoded by libwebp. Each runs on one thread.
The benchmark alternates which library goes first and sums the best of seven
times for each image. Encoding time includes importing the pixels.

The tables show **QuickWebP / libwebp** on an Apple M6. Size is the change
in total bytes relative to libwebp. The same method number can imply different
amounts of work. QuickWebP maps [methods 0–6](../docs/libwebp.md) to two
lossy and three lossless effort levels.

## 24 Kodak photos

| Setting | Encode ms | Decode ms | Size | PSNR dB | SSIM dB |
| --- | ---: | ---: | ---: | ---: | ---: |
| Lossy q75 m0 | 25.1 / 109.6 | 32.4 / 48.9 | −4.7% | 36.31 / 36.31 | 13.08 / 13.08 |
| Lossy q75 m4 | 36.2 / 379.5 | 32.8 / 46.8 | −1.5% | 36.30 / 36.19 | 13.09 / 13.23 |
| Lossy q90 m4 | 51.4 / 479.5 | 52.8 / 81.6 | +0.2% | 40.76 / 40.71 | 16.61 / 16.93 |
| Lossless m0 | 20.8 / 423.4 | 34.4 / 103.6 | +2.1% | exact | |
| Lossless m4 | 50.6 / 2838.7 | 45.8 / 93.3 | −1.1% | exact | |
| Lossless m6 | 3845.5 / 4744.2 | 44.7 / 91.6 | −1.8% | exact | |
| Lossless m6 q100 | 3768.9 / 84060.0 | 45.8 / 90.5 | −1.4% | exact | |

## Five images with alpha

By default both libraries may change the RGB of fully transparent pixels.
The benchmark skips those RGB samples when calculating PSNR. Pass `--exact`
before the library paths to include them.

| Setting | Encode ms | Decode ms | Size | PSNR dB | Size with `--exact` |
| --- | ---: | ---: | ---: | ---: | ---: |
| Lossy q75 m0 | 4.6 / 17.9 | 2.5 / 4.8 | −14.9% | 33.09 / 33.09 | −14.4% |
| Lossy q75 m4 | 8.7 / 77.3 | 2.6 / 4.0 | −0.1% | 32.96 / 33.02 | +7.7% |
| Lossy q90 m4 | 9.2 / 80.5 | 3.1 / 5.0 | +2.0% | 34.38 / 34.23 | +5.7% |
| Lossless m0 | 3.1 / 16.5 | 2.0 / 6.0 | −14.8% | exact | −13.9% |
| Lossless m4 | 13.7 / 377.8 | 2.7 / 4.8 | +4.0% | exact | +3.8% |
| Lossless m6 | 238.3 / 789.5 | 2.9 / 4.9 | −0.9% | exact | −3.0% |

## File size by image set

| Images | Lossy q75 m0 | Lossy q75 m4 | Lossy q90 m4 | Lossless m0 | Lossless m4 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 24 Kodak photos | −4.7% | −1.5% | +0.2% | +2.1% | −1.1% |
| 30 mixed images from scikit-image | −3.1% | −0.7% | +0.2% | −5.7% | −1.5% |
| 37 cutouts (`pngimg`) | −11.8% | +1.5% | +4.0% | −12.5% | −2.2% |
| 13 web pages (`screenshot_web`) | −3.1% | **+6.5%** | **+6.0%** | −34.2% | +3.3% |
| 35 icons (`icon_512`) | −42.4% | +1.7% | +2.4% | −35.0% | **+5.6%** |

The last three are from the [QOI benchmark suite](https://qoiformat.org/benchmark/): every fifth cutout, every sixth icon and all pages that fit in 16383 pixels, by name.

## Lossless encoding time (ms)

QuickWebP spends more time searching for repeated patterns in graphics than
in photos. Method 4 skips the final search pass when the estimated savings
are small. Method 6 runs the full search.

| Images | m0 | Speedup | m4 | Speedup | m6 | Speedup | Size at m6 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| scikit-image | 12 / 190 | 16× | 46 / 991 | 21× | 1665 / 3698 | 2.2× | −1.6% |
| Cutouts | 187 / 2027 | 11× | 345 / 13985 | 40× | 19633 / 20223 | 1.0× | −4.6% |
| Web pages | 238 / 1193 | 5.0× | 664 / 12002 | 18× | 11435 / 14217 | 1.2× | −6.5% |
| Icons | 31 / 159 | 5.0× | 204 / 1912 | 9.4× | 2317 / 9464 | 4.1× | −7.0% |

At method 6 with quality 100, where libwebp searches longest, icons are 2.7% smaller and take 2.3 s instead of 28.8 s.

Individual files can differ substantially from the totals. At method 4,
eight of the 35 icons grew by more than 10%, with the largest increase at
24%. One cutout grew by 13%.

The [generated drawings](../tests/libwebp/efficiency.c) show a wider range.
At method 0, a plain gradient was 80% smaller and a page of text was 91%
larger. At method 4, a sprite sheet grew by 24%, a page of text by 32% and
a radial gradient by 84%. Even at method 6 and quality 100, a dithered
200-color image grew by 30% and a soft shadow by 19%.

## Lossy image quality at method 4

Higher values are better. PSNR uses the combined squared error across the
image set. SSIM is the mean of the per-image scores in dB from libwebp's
`WebPPictureDistortion`.

| Images | q75 PSNR dB | q75 SSIM dB | q90 PSNR dB | q90 SSIM dB |
| --- | ---: | ---: | ---: | ---: |
| Kodak | 36.30 / 36.19 | **13.09 / 13.23** | 40.76 / 40.71 | **16.61 / 16.93** |
| scikit-image | 37.56 / 37.44 | 19.71 / 19.41 | 41.48 / 41.47 | **23.47 / 23.63** |
| Cutouts | 35.64 / 35.34 | 18.03 / 17.76 | 37.90 / 37.67 | 20.91 / 20.77 |
| Web pages | 39.27 / 38.73 | 21.00 / 20.43 | 41.16 / 40.97 | 23.53 / 23.32 |
| Icons | 40.81 / 39.86 | 21.42 / 20.68 | 43.47 / 42.92 | 24.11 / 23.84 |

On the Kodak photos, QuickWebP scored slightly higher on PSNR and lower on
SSIM at both quality settings. For images with soft alpha masks, also check
file size. Some were up to 27% larger at method 4.
