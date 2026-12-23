# QuickWebP for Node.js and Bun

Download [quickwebp-0.6.1.tgz](https://github.com/Hafaux/quickwebp/releases/download/v0.6.1/quickwebp-0.6.1.tgz). Install locally with `npm install ./quickwebp-0.6.1.tgz` or `bun add ./quickwebp-0.6.1.tgz`. The package includes TypeScript types and the native codec for Apple Silicon, Linux arm64 and x64 with glibc 2.34+, and Windows x64.

```js
import { encode, decode } from "quickwebp";

const pixels = new Uint8Array([255, 0, 0, 255, 0, 0, 255, 0]);
const webp = encode(pixels, 2, 1, { lossless: true });
const { width, height, rgba } = decode(webp);
```

Pass straight RGBA8 as a `Buffer`, `Uint8Array`, `Uint8ClampedArray` or `ArrayBuffer`. Lossy quality defaults to 75. `quality: 100` still uses lossy color. Set `lossless: true` to preserve all four channels. Use `effort: 0` for speed, `1` for smaller files or `2` for extra lossless compression. Alpha stays exact unless you set `alphaLevels` (2–256) or `alphaLut` (256 bytes).

`encode()` and `decode().rgba` return plain `Uint8Array` values. Use `.slice()` for an independent copy or `.subarray()` for a shared view.

## Reuse buffers

```js
import { Codec } from "quickwebp";

const codec = new Codec({ threads: 1 });
try {
  const output = new Uint8Array(4096);
  const pixels = new Uint8Array(64 * 64 * 4).fill(255);
  const n = codec.encodeInto(pixels, 64, 64, output, { quality: 85, effort: 1 });
  const image = output.subarray(0, n);
  const { width, height } = codec.info(image);
  codec.decodeInto(image, pixels, { stride: width * 4 });
} finally {
  codec.close();
}
```

`stride` is in bytes. Keep input and output separate. A short buffer raises a `RangeError` with `code === "ERR_QUICKWEBP_OUTPUT"` and `required` bytes. Discard output after a decoding failure.

Calls are synchronous. For a server, run them in a worker and reuse one `Codec` per worker. Use `threads: 1` when parallelizing across images. Use [trusted still images](https://github.com/Hafaux/quickwebp/blob/v0.6.1/SECURITY.md). Default decoder limits are 32 million pixels, 256 MiB input and 512 MiB workspace. These limits exclude output and encoder memory.

## Build locally

From the repository root, use CMake 3.21+, Clang or GCC and Node.js headers. Set `NODE_INCLUDE_DIR` to the directory containing `node_api.h` if necessary. On Windows also pass `-DNODE_LIBRARY=path/to/node.lib`.

```sh
cmake -S bindings/js -B build-js -DQUICKWEBP_FETCH_SIMDE=ON
cmake --build build-js --config Release --parallel
cmake --install build-js --config Release --prefix "$PWD/build-js/package"
node bindings/js/test.cjs ./build-js/package
bun bindings/js/test.cjs ./build-js/package
```
