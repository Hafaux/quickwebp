# QuickWebP 0.4.0 benchmark records

Open `QuickWebP-results.html` locally. The report has separate views for lossy and lossless encoding, decoding, concurrent callers and the C default change. Each view displays one metric at a time. All charts are generated from the included records.

## Verify the numbers offline

Use Python 3.10 or later in this directory.

```sh
python3 workbench/release_report.py records regenerated
python3 workbench/portable_bench/report.py records/wheel-1.json.gz
```

The first command checks the three reports, recalculates the percentiles, checks shared inputs and rebuilds the HTML. The separate C record includes five timed passes, one sample per image and setting, plus the hashes of both measured libraries.

## Repeat the measurements

The guide in `workbench/portable_bench/README.md` includes the command and a checksum-verified download helper for the 29 source images. Supply the Mac arm64 wheel from the [release](https://github.com/Hafaux/quickwebp/releases/tag/v0.4.0) for the corresponding build, or run the same workload on a different supported machine. Keep each of the three output reports.

The native C study compares the shipped M6 builds for 0.3.0 and 0.4.0 on the separate development corpus. See [the reproduction notes](https://github.com/Hafaux/quickwebp/blob/v0.4.0/docs/benchmarks.md#c-defaults). The package includes the client, driver and header. It excludes native binaries and image data.

The complete [source tree](https://github.com/Hafaux/quickwebp/tree/v0.4.0) includes the build and validation tools. These records describe this Mac and workload. They establish no performance estimates for Windows, Linux or other CPUs.
