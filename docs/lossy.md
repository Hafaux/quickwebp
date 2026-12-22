# Lossy WebP 0.2.0 on Apple M6

See [the v0.3.0 measurements](presets.md) for the faster encoder and the new compact preset.

QuickWebP 0.2.0 adds lossy still images with exact transparency. These measurements cover native in-memory calls at quality 75 on one 12-core M6 with 16 GB of RAM. [Download the interactive comparison](https://github.com/Hafaux/quickwebp/releases/download/v0.2.0/QuickWebP-results.html) or the [source and raw measurements](https://github.com/Hafaux/quickwebp/releases/download/v0.2.0/QuickWebP-benchmarks.zip).

## Saving and opening images

We held back 2,565 images from the [QOI benchmark collection](https://qoiformat.org/benchmark/) during lossy tuning. Together they contain 1,175,271,591 pixels. The [fixed split](../evidence/diagnostic-split.json) predates the lossy work. We had previously used both groups for lossless measurements.

| Operation | QuickWebP | Fastest matching alternative | Speed ratio | QuickWebP wins |
| --- | ---: | --- | ---: | ---: |
| Save as lossy WebP | 1.380 s | libwebp method 0, raw alpha, 9.852 s | 7.14× | 2,560 / 2,565 |
| Open Google default files | 1.967 s | WPD auto, 2.568 s | 1.31× | 2,143 / 2,565 |
| Open Google fast files | 2.363 s | WPD, 4 workers, 3.042 s | 1.29× | 2,174 / 2,565 |
| Open QuickWebP files | 1.073 s | WPD auto, 2.998 s | 2.79× | 2,221 / 2,565 |

Times sum the median of three calls for each image. The fastest alternative uses one fixed configuration for the whole row. Wins count images where QuickWebP took less time than that configuration. For each decoding comparison both sides received exactly the same files. Google's default setting uses libwebp method 4. Its fast setting uses method 0.

**Pixel checks.** Every QuickWebP file decoded to exactly the same RGBA bytes as a Google method 0 file at the same quality. Every alpha value matched the original image, and one worker produced the same file as automatic scheduling. QuickWebP's decoder matched the independent libwebp 1.6.0 decode byte for byte on all 7,695 inputs. This includes hidden RGB. Lossy encoding can change colors from the original even at quality 100. On unusually detailed, high-quality images the VP8 header limit can require [different prediction modes](codec.md#lossy-color-and-exact-alpha).

**File sizes.** With normal alpha compression the newer libwebp method 0 build took 10.888 s and produced 111.87 MB. QuickWebP ran 7.89× as fast as that configuration and produced 102.98 MB, 7.95% less in total. QuickWebP made 2,316 files smaller and 123 larger. The fastest Google setting saved time by writing raw alpha. Its files totaled 529.09 MB. Google's default method 4 uses different color decisions and produced 87.06 MB. QuickWebP files took 18.29% more space than method 4. Here MB means one million bytes.

The QuickWebP encoder chooses probabilities from the actual symbols and can emit eight coefficient streams. That can save space and allow several rows to decode in parallel. The comparison on Google's default files is the better estimate for opening an existing collection. The result on QuickWebP files describes a workflow where you control the encoder.

## How much depends on the worker count?

The first comparison below gives every competing implementation free selection of its fastest matching configuration separately for each image. The second compares one QuickWebP worker against the fastest fixed one-worker libwebp or WPD configuration. A value above 1 means QuickWebP finished sooner.

| Operation | Best alternative per image | One worker each |
| --- | ---: | ---: |
| Save as lossy WebP | 7.04× (2,560 wins) | 3.62× (2,565 wins) |
| Open Google default files | 1.26× (2,023 wins) | 1.19× (1,880 wins) |
| Open Google fast files | 1.24× (2,065 wins) | 1.25× (2,093 wins) |
| Open QuickWebP files | 2.71× (2,202 wins) | 1.22× (2,024 wins) |

## Where the results vary

| Images | Count | Save | Open Google default | Open Google fast | Open QuickWebP |
| --- | ---: | ---: | ---: | ---: | ---: |
| Opaque | 1,910 | 6.94× | 1.31× | 1.27× | 2.95× |
| With transparency | 655 | 7.60× | 1.28× | 1.31× | 2.40× |
| Photo collections | 136 | 9.83× | 1.30× | 1.26× | 3.53× |
| Small | 1,192 | 2.86× | 1.37× | 1.29× | 2.03× |
| Large | 226 | 10.67× | 1.34× | 1.31× | 3.03× |

The subsets overlap. Small images have at most 65,536 pixels. Large images exceed 1,048,576 pixels. Each column selects the fastest matching fixed alternative again for that subset. Small files are more sensitive to timer resolution and scheduling.

The fastest fixed competitor beat QuickWebP on 5 saves and 421 opens of Google default files. One more default decode was a tie. Of those decode losses, 232 were on small images. The median individual speed ratio was 3.75× when saving and 1.27× when opening Google default files. This gives a small icon the same weight as a large photo.

All five save losses had a wide spread between the three automatic timings. For example, the 262,144-pixel pipe texture took 0.69, 10.54 and 8.80 ms. The median of 8.80 ms stays in the result. Single-worker QuickWebP won all five against single-worker libwebp. Summing each of the three rounds separately, including slow calls, gives 6.71× to 6.76× for saving against the fixed raw-alpha setting. The timings alone cannot tell us why those calls stalled.

## Other implementations

The following comparisons use separate images and the same release library. The 64 development images and WPD files were available during development. Their results are separate from the 2,565-image comparison.

### Development set

| Encoder on 64 images | Time | Total bytes | RGB PSNR | Luma SSIM | Files with different pixels from method 0 |
| --- | ---: | ---: | ---: | ---: | ---: |
| QuickWebP | 33.55 ms | 2,817,764 | 34.75 dB | 0.96047 | 0 |
| libwebp method 0, raw alpha | 208.92 ms | 3,868,186 | 34.75 dB | 0.96047 | 0 |
| libwebp method 0 | 213.85 ms | 2,931,444 | 34.75 dB | 0.96047 | 0 |
| libwebp method 0, one segment, raw alpha | 208.35 ms | 3,831,598 | 34.89 dB | 0.95995 | 59 |
| [Go vpx](https://github.com/gen2brain/vpx/tree/294fe4b1cc91d425b1258eac13f2de5e12478e34) | 312.14 ms | 2,792,788 | 34.81 dB | 0.95983 | 64 |
| [ZenWebP](https://github.com/imazen/zenwebp) | 452.62 ms | 2,698,090 | 34.40 dB | 0.96118 | 61 |
| libwebp method 4 | 716.25 ms | 2,442,176 | 34.62 dB | 0.96265 | 63 |

Method 4 yielded the smallest total here. For an application where storage matters more than latency, compare file sizes and visual quality before choosing an encoder. The supplemental [quality metrics](../workbench/vp8/quality.c) composite onto black, pool RGB squared error and weight 8×8 luma windows by pixel count. They do not measure every kind of visible difference.

Opening the 64 default Google files took 52.14 ms with QuickWebP and 69.10 ms with WPD at four workers. QuickWebP won 59 of 64. This comparison also included Apple ImageIO, image-webp, ZenWebP and rusty-webp. The rusty-webp adapter differed from the reference on one default and one fast Google file. All tested decoders in this group agreed on the QuickWebP files.

### Video codecs on opaque stills

[libvpx](https://github.com/webmproject/libvpx/tree/98963ebe80f355b543f3201154d081d7e396bb9f) encoded 57 opaque images as VP8 keyframes. This comparison excludes the seven transparent images. The adapter uses QuickWebP's RGBA conversion, reuses codec contexts and wraps each frame in WebP. We measured 16 real-time configurations at quantizer 20, which uses a different scale from WebP quality. The fastest used four threads, speed −16 and eight partitions.

| Encoder | Time | Total bytes | RGB PSNR | Luma SSIM |
| --- | ---: | ---: | ---: | ---: |
| QuickWebP at 75 | 30.30 ms | 2,641,400 | 34.58 dB | 0.95854 |
| libvpx at quantizer 20 | 125.82 ms | 2,433,364 | 34.00 dB | 0.95154 |

QuickWebP won all 57 saves, ran 4.15× as fast overall and used 8.55% more space. The decoded colors differed on every image. QuickWebP scored higher on both metrics in aggregate. The two settings have different file sizes and quality, so the ratio describes just this pair of settings.

On libvpx files QuickWebP decoded in 22.16 ms against 56.04 ms for [FFmpeg](https://github.com/FFmpeg/FFmpeg/tree/43ba638651477b8ffe1eb200f3dad281453dda43) VP8 at eight threads. On QuickWebP files those decoders took 23.94 and 50.96 ms respectively. The video decoders got the same interpolated RGBA conversion. FFmpeg differed from the reference on one method 0 file. The raw records include these comparisons.

### WPD's own inputs

On the three lossy stills in [WPD's benchmark script](https://github.com/halidecx/wpd/blob/32db2ea1759d2ebf05b6c38bc0d99d84b5876c17/scripts/bench.sh), QuickWebP took 3.021 ms against 4.229 ms for WPD at four workers. QuickWebP won all three. Across all 11 lossy stills in the [pinned collection](https://github.com/halidecx/wpd-test-data/tree/54b2d0e2876c4ca223e29a47c1871bad1ac6ad56), QuickWebP took 3.312 ms against 4.538 ms and won six. These timings use our harness and full RGBA output.

## Measurement details

- The [measured revision](https://github.com/Hafaux/quickwebp/commit/7ebea92e3cfb66c7a16eb5d816c77edae5dddd50) used macOS 27.2.1, Apple clang 21, Rust 1.100.1, Go 1.27.5 and Python 3.12.16. The M6 ZIP contains the exact measured codec library. The release adds the result viewer and documentation. No comparison library is needed by the runtime.
- The main comparison includes [libwebp 1.6.0](https://github.com/webmproject/libwebp/tree/v1.6.0) and [a newer upstream revision](https://github.com/webmproject/libwebp/tree/c8ddddc0e139ed3d5a853704b9c6e923ff71ddc5) with threading enabled and disabled. The newer build also ran method 0 with raw alpha and with eight partitions as separate settings. [WPD](https://github.com/halidecx/wpd/tree/32db2ea1759d2ebf05b6c38bc0d99d84b5876c17) ran with 1, 2, 3, 4, 6, 8 and automatic workers. The speed comparisons require the same decoded pixels throughout the selected group.
- The [runner](../workbench/vp8/race.py) validates outputs before timing, then randomly interleaves codecs on each input. Encoding includes importing RGBA, writing a complete file and releasing the output. Decoding ends with straight RGBA in a caller-supplied buffer. Contexts can be reused. Disk access, validation, Python calls and quality calculations are outside the timers. The machine was in normal use with other background processes.
- The reserved run used one shuffled pass with three rounds of a single call per implementation per image. The development and video suites used three rounds with a calibration target of 0.2 ms. The WPD files used nine rounds with a 1 ms target in each of three shuffled passes. For WPD we took the median within each pass and then the median across passes for each image before summing.
- These are warm single-caller latencies. Parallelism costs CPU time and can change the ranking under concurrent load. Windows x64 passed the lossy checks under emulation. There are no physical Windows or non-M6 speed measurements here. The results describe the tested builds and workloads. They cannot establish a universal speed record.

[Reproduce the measurements](../workbench/vp8/README.md) · [Check the binaries](releases.md) · [Codec details](codec.md) · [Lossless results](benchmarks.md)
