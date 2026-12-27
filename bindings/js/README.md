# QuickWebP for Node.js and Bun

[Build the native package](#build-locally), then install it from your app directory with `npm install /path/to/quickwebp/build-js/package` or `bun add /path/to/quickwebp/build-js/package`. TypeScript declarations are included.

```js
import { encode, decode } from "quickwebp";

const pixels = new Uint8Array([255, 0, 0, 255, 0, 0, 255, 0]);
const webp = encode(pixels, 2, 1, { lossless: true });
const { width, height, rgba } = decode(webp);
```

Pass straight RGBA8 as a `Buffer`, `Uint8Array`, `Uint8ClampedArray` or `ArrayBuffer`.
The default is lossy quality 75. Even quality 100 is lossy. Use `lossless: true` for exact RGBA.
Set `effort` to 0 for speed, 1 for smaller files or 2 for extra lossless compression.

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

Calls are synchronous. On a server, reuse one `Codec` per worker with `threads: 1`.
[Isolate decoding](https://github.com/Hafaux/quickwebp/blob/main/SECURITY.md) for user uploads.

## Build locally

From the repository root, use CMake 3.21+, Clang or GCC and Node.js headers. Set `NODE_INCLUDE_DIR` to the directory containing `node_api.h` if necessary. On Windows also pass `-DNODE_LIBRARY=path/to/node.lib`.

```sh
cmake -S bindings/js -B build-js -DQUICKWEBP_FETCH_SIMDE=ON
cmake --build build-js --config Release --parallel
cmake --install build-js --config Release --prefix "$PWD/build-js/package"
node bindings/js/test.cjs ./build-js/package
bun bindings/js/test.cjs ./build-js/package
```
