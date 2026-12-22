# Lossy WebP presets in QuickWebP 0.3.0

At quality 75 on an Apple M6, **fast** used 18.3% less elapsed time and 27.3% less CPU time than v0.2.0. All 2,565 files were byte-for-byte identical to v0.2.0. Against Google's method 0 with normal alpha compression, fast encoded at **10.71× the speed** and produced **7.95% smaller files** in total. Both encoders gave the same decoded RGBA on every image.

**Compact** encoded at **29.71× the speed** of Google's default method 4. Its total output was **0.60% larger**. Its overall RGB PSNR was higher and its luma SSIM was lower than method 4. Compact makes different color decisions. Both QuickWebP modes preserved all alpha values.

[Interactive comparison](https://github.com/Hafaux/quickwebp/releases/download/v0.3.0/QuickWebP-results.html) · [Raw samples and source](https://github.com/Hafaux/quickwebp/releases/download/v0.3.0/QuickWebP-benchmarks.zip) · [How to run the benchmarks](../workbench/vp8/README.md#compare-the-lossy-presets)

## Saving 2,565 images

Use `mode="lossy"` for fast or `mode="lossy-compact"` for compact. These are native in-memory calls with one caller and automatic worker selection. Process CPU time adds work across threads.

| Encoder | Elapsed | CPU | Total bytes | RGB PSNR | Luma SSIM |
| --- | ---: | ---: | ---: | ---: | ---: |
| QuickWebP fast | 1.051 s | 5.921 s | 102,981,642 | 34.884 dB | 0.97438 |
| QuickWebP compact | 1.193 s | 7.923 s | 87,542,922 | 34.953 dB | 0.97456 |
| QuickWebP v0.2.0 | 1.287 s | 8.143 s | 102,981,642 | 34.884 dB | 0.97438 |
| Google method 0 | 11.254 s | 13.958 s | 111,873,546 | 34.884 dB | 0.97438 |
| Google method 4 | 35.434 s | 42.876 s | 87,019,834 | 34.745 dB | 0.97526 |
| Google method 0, raw alpha | 10.236 s | 11.291 s | 529,092,048 | 34.884 dB | 0.97438 |

- Fast finished sooner than method 0 on 2,565 images. Its files were smaller on 2,316, equal on 126 and larger on 123. Against method 0 with uncompressed alpha, fast ran at 9.74× the speed. Storing alpha raw increases bytes substantially on this collection.
- Compared with method 4, fast produced 18.34% larger files. Compact finished sooner than method 4 on 2,565 images. Its files were smaller on 1,513, equal on 3 and larger on 1,049.
- Compared with fast, compact used 13.5% more elapsed time and 33.8% more CPU for 15.0% fewer bytes in total. Per-image size and quality vary.

The fast preset saved 57.6% of the CPU time used by method 0 with normal alpha compression. The compact preset saved 81.5% of the CPU time used by method 4. Against v0.2.0, compact took 7.3% less elapsed time and 2.7% less CPU time.

## Effect of image content

Ratios above 1 mean QuickWebP saved the group sooner. Size differences compare total file bytes within that group. Negative numbers mean smaller QuickWebP output.

| Group | Images | Fast speed vs method 0 | Fast bytes vs method 0 | Compact speed vs method 4 | Compact bytes vs method 4 |
| --- | ---: | ---: | ---: | ---: | ---: |
| Photos | 136 | 12.92× | -4.80% | 35.13× | +2.06% |
| Textures | 1,301 | 7.64× | -4.52% | 21.21× | -6.20% |
| Screenshots | 569 | 10.17× | -3.88% | 27.42× | +4.18% |
| Icons | 385 | 8.03× | -32.45% | 33.49× | +3.66% |
| Cutouts | 174 | 16.25× | -15.84% | 42.24× | +3.09% |

## Giving each image its fastest Google setting

For each image, take the best median time from method 0 with normal alpha, method 0 with raw alpha and method 4. This comparison charges Google no time for choosing the fastest setting. Fast still ran at 9.64× that combined speed and won on 2,565 images. Compact ran at 8.49× that speed and won on 2,565 images. File sizes in the tables above always use a fixed setting.

Against method 0 with normal alpha compression, the median speed ratio per image was 5.84×. This gives a small icon the same weight as a large photo. Summing each of the three timed rounds separately, including slow calls, gives a range of 10.50× to 10.92× for fast.

## Opening the same files

Each decoder received the same bytes and wrote the same RGBA pixels as an independent libwebp decoder. Each cell gives elapsed time followed by CPU time. Files produced by different encoders can have different decoding costs. See the [v0.2.0 comparison](lossy.md) for measurements on files created by Google and others.

| Input | QuickWebP 0.3.0 | QuickWebP 0.2.0 | WPD | Google libwebp |
| --- | ---: | ---: | ---: | ---: |
| Fast | 1.011 s / 4.780 s | 1.013 s / 5.150 s | 3.213 s / 8.741 s | 3.497 s / 4.573 s |
| Compact | 1.022 s / 4.781 s | 1.014 s / 5.162 s | 2.749 s / 7.551 s | 3.273 s / 4.374 s |

Compared with v0.2.0, the decoder used about 7% less CPU time for both inputs. Elapsed time changed by less than 1% in aggregate, with a small increase on compact files. On compact icons it increased from 39.91 ms to 42.49 ms. Google used the least total CPU for decoding both collections. QuickWebP finished first overall and beat WPD on 2,421 fast files and 2,477 compact files.

## One worker and automatic scheduling

This smaller comparison uses the 64 development files, including grayscale and RGB versions of one chessboard. Each cell is total save time in milliseconds. One worker also disables libwebp's threading option. QuickWebP returned identical files with either setting on both collections.

| Encoder | One worker | Auto |
| --- | ---: | ---: |
| QuickWebP fast | 54.19 | 24.99 |
| QuickWebP compact | 87.46 | 28.47 |
| QuickWebP v0.2.0 | 71.06 | 30.03 |
| Google method 0 | 228.25 | 208.45 |
| Google method 4 | 740.59 | 691.16 |
| Google method 0, raw alpha | 218.62 | 203.71 |

## Measurement details

- [Measured source](https://github.com/Hafaux/quickwebp/commit/686747d0c61fa654e4c8fef3128eece97d02e3ec) on a 12-core Apple M6, 16 GB of RAM, macOS 27.2.1 and Apple clang 21. The results describe these workloads and this machine. Windows x64 checks used emulation and provide no native Windows timings.
- We reused the [fixed split](../evidence/diagnostic-split.json) of the [QOI benchmark collection](https://qoiformat.org/benchmark/). The 2,565-image run covers 1,175,271,591 pixels with distinct input hashes. We had seen earlier aggregate and group results on these images. We used the 64 development files and 256 diagnostic images to compare experimental settings.
- Controls include the [previous release](https://github.com/Hafaux/quickwebp/releases/tag/v0.2.0), [libwebp](https://github.com/webmproject/libwebp/tree/c8ddddc0e139ed3d5a853704b9c6e923ff71ddc5) with threading enabled for automatic runs, and [WPD](https://github.com/halidecx/wpd/tree/32db2ea1759d2ebf05b6c38bc0d99d84b5876c17). Google method 0 and method 4 use normal alpha compression unless labeled raw.
- The [runner](../workbench/vp8/presets.py) shuffles implementation order per image. An untimed correctness pass exercises the encoders first. We time one call per implementation in each of three rounds per image for the fixed comparison, or five rounds for the development files. The tables sum per-image medians. One call includes RGBA import, encoding, returning a complete WebP file and freeing it. Decoding uses a caller-provided output buffer. Disk I/O, Python overhead and validation are outside the [timed calls](../workbench/cpu.c).
- [Quality measurements](../workbench/vp8/quality.c) use decoded RGB composited onto black. PSNR pools squared error across the collection. SSIM uses 8×8 luma windows, weighted by pixels. Higher is better for both. Equal quality settings do not guarantee equal visual quality.
