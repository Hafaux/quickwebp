# Zerolang and lossless WebP

This experiment measured the v0.4.0 code. The stand-alone comparison kernel still builds on its own. For the original measurements, including the `inside.py` and `rows.py` experiments that replace parts of that codec, use the [complete v0.4.0 source](https://github.com/Hafaux/quickwebp/tree/v0.4.0/workbench/zero) with the matching benchmark harness. The 0.5 encoder and decoder have different inner loops.

The encoder looks for runs that can copy the previous pixel or the pixel above it. For each block of 64 pixels it builds two 64-bit masks. A set bit means all four channels match at that position. The next step checks for four consecutive matches and prices the possible copies.

This experiment tests that operation and a row reconstruction step during decoding. It uses [Zerolang 0.14.2](https://github.com/vercel-labs/zerolang/releases/tag/v0.14.2). The annotated hex files are the executable source for the routines. The instruction comments help readers follow the bytes.

* `equal64.hex` compares the first and last 256 bytes of one buffer. The buffer may overlap itself and must be at most 4,096 bytes. The function returns zero below 256 bytes. For a row wider than 960 pixels, the above-row comparison stays in C.
* `neighbors.hex` compares both neighbors in one call. Its [contract](neighbors.json) admits two possibly overlapping read-only spans of 260 and 256 bytes. It returns two 64-bit integers in x0 and x1. It works at every supported image width. Each group of 32 comparisons is transposed so that the four bytes of each 32-bit lane hold flags eight pixels apart. Complementary weights place one flag per output bit. Adding the lanes is exact because each bit position has a single contributor.

## Run on Apple Silicon

From the project directory, after building the baseline libraries and preparing the benchmark inputs, place the pinned `zero` executable on PATH or pass its location with `--zero`.

```sh
python workbench/zero/verify.py
python workbench/zero/inside.py
python workbench/zero/rows.py
```

The first command lints and verifies each leaf, checks both instruction decoders agree, packs it, verifies the reviewed hash, and checks the loaded code byte for byte before calling it. It compares outputs with a scalar reference on singleton bits, mixed masks, misalignment and overlapping ranges. It times the routines in three passes with shuffled order, nine measured rounds after warm-up, two working sets and four distances.

The second command substitutes each option in a separate build of the full encoder. It keeps the original logic at the beginning and end of the range. On 64 development images and the fixed 256-image diagnostic split it checks every Fast stream against WLL, every Compact stream against the production version, and every distinct reference output with libwebp. It records individual samples in `.work/zero/inside.jsonl.gz`. Use `--dev` for the 64 development files alone.

The third command tests [rows.hex](rows.hex). This routine reconstructs three rows of 64 pixels using the already decoded RGBA row above, three rows of residuals and two constant byte permutations. Each output row is a separate 256-byte write span in the [contract](rows.json). The routine can handle this combination of transforms because adding green back into red and blue commutes with the sums down each column, modulo 256.

The decoder trial compares the four-row C implementation with three-row blocks in C and Zerolang. It tests the image-webp streams on the same input split, using one worker and automatic scheduling. Each test checks the entire decoded image. A separate instrumented build counts how many blocks used the new code. The comparison records both all inputs and the subset that entered the block. Tail columns, the first row and final rows outside a complete block are handled by C. The raw samples are in `.work/zero/rows.jsonl.gz`.

The verifier uses the `zerolang-neon-arm64-v1` profile and `linux-aarch64` target. The three routines do no system calls, use no stack and touch only argument, return and caller-saved registers shared with the host ABI. The Mac timing harness embeds the exact bytes with `.incbin` and runs them locally. Verification checks the machine code against the supported profile. We separately test the math and the image output. This experiment provides no proof of the codec's overall correctness.

Run `python workbench/zero/isa_checks.py` with Capstone installed to check six individual ARM instructions and list related instructions in the local Mac binary. The pinned verifier accepted the tested forms of ADD, TBL and UABD. It rejected the tested vector ADDP under its policy and could not decode the tested UDOT and vector RBIT. The alternative C version called `pairwise` uses NEON ADDP. All C controls and the shipping codec build without the Zerolang toolchain. Windows uses a separate C implementation of these masks with SSE2 or AVX2 intrinsics.

## Independent check of the pixel math

The optional [equivalence checker](equivalence.py) uses Capstone 5.0.9 and z3-solver 4.16.0.0. Run `python workbench/zero/equivalence.py` with these installed. It takes the same verified bytes, disassembles them independently, and models the particular instructions used by these leaves. It treats memory as arbitrary bytes, including aliased inputs. For each path and return register it asks whether any input can disagree with the direct scalar definition of a match. An unsatisfiable result means no disagreement exists in that model. A separate control swaps one permutation in the model and requires a counterexample.

Run `python workbench/zero/row_math.py` for the decoder equations. With the two fixed permutation tables, each of the 768 output bytes is a sum of input bytes modulo 256. [The checker](row_math.py) models the instructions and compares the coefficient of each named input byte with the scalar definition. A control swaps two channel indices and must disagree. The native harness checks the permutation bytes in the loaded library as well as the instructions.

These checks depend on their instruction models and disassembler. Native tests exercise the real CPU, the calling convention and full image outputs.

After both independent checks, run `python workbench/zero/report.py`. It verifies that all reports refer to the same machine code and rebuilds each timing total from the raw samples. Use `--dest records/zero` to check a bundled run without compiling or executing any ARM code. The optional proof tools used the Python wheel for Capstone 5.0.9, which reports 5.0.7 at runtime.

## What changed in a complete WebP call

The Apple M6 study used 320 images, three passes and seven shuffled samples per image. The entries below are total milliseconds for the whole collection, taking the median of the three passes. Decoding used lossless streams from image-webp. The row routine ran on 308 of 320 images. The other 12 remain in the totals.

| Operation | Workers | Production C | Zerolang | Comparable C |
|---|---|---:|---:|---:|
| Fast save | Automatic | 67.33 | 66.74 | — |
| Fast save | One | 157.64 | 157.83 | — |
| Compact save | Automatic | 157.76 | 157.31 | — |
| Compact save | One | 506.06 | 506.49 | — |
| Open | Automatic | 88.37 | 87.54 | 87.40 |
| Open | One | 284.88 | 284.96 | 283.95 |

The save columns use `neighbors.hex`, which computes both comparisons. The open columns use `rows.hex`. The last column changes the C decoder to use the same three-row grouping as the verified routine. The small differences changed direction between worker settings. The results support keeping the portable C code in the main build.
