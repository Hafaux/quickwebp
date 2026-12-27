// SPDX-License-Identifier: Apache-2.0
// Test the installed package, including its binary loader.
"use strict";
const assert = require("node:assert/strict");
const path = require("node:path");
const { pathToFileURL } = require("node:url");
const pkg = process.argv[2] ? path.resolve(process.argv[2]) : "quickwebp";
const q = require(pkg);

const w = 57, h = 31, row = w * 4, stride = row + 9;
const pixels = Uint8ClampedArray.from({ length: row * h }, (_, i) =>
  i % 4 === 3 && i % 7 === 0 ? 0 : (i * 197 + (i >> 5)) % 256);
const input = Buffer.alloc((h - 1) * stride + row + 10, 0xcb);
const padded = input.subarray(5, -5);
for (let y = 0; y < h; ++y) padded.set(pixels.subarray(y * row, (y + 1) * row), y * stride);
const original = Buffer.from(input);
const tight = Buffer.from(pixels);
const codec = new q.Codec({ threads: 1, cacheLimit: 65536 });

function expectBytes(bytes) {
  assert.ok(bytes instanceof Uint8Array);
  assert.equal(Buffer.isBuffer(bytes), false);
  const first = bytes[0];
  bytes.slice(0, 1)[0] ^= 255;
  assert.equal(bytes[0], first);
}

function expectShort(fn, size) {
  assert.throws(fn, error => error instanceof RangeError &&
    error.code === "ERR_QUICKWEBP_OUTPUT" && error.required === size);
}

for (const opts of [
  { lossless: true, effort: 0 }, { lossless: true, effort: 1 }, { lossless: true, effort: 2 },
  { quality: 81, effort: 0 }, { quality: 81, effort: 1 }, { quality: 100 },
]) {
  const encoded = q.encode(pixels, w, h, opts);
  expectBytes(encoded);
  assert.equal(Buffer.from(encoded.subarray(0, 4)).toString(), "RIFF");
  assert.deepEqual(codec.info(encoded), { width: w, height: h });
  const expected = q.decode(encoded);
  expectBytes(expected.rgba);
  assert.equal(expected.width, w);
  assert.equal(expected.height, h);
  for (let i = 3; i < pixels.length; i += 4) assert.equal(expected.rgba[i], pixels[i]);
  if (opts.lossless) assert.deepEqual(Buffer.from(expected.rgba), tight);

  const dest = Buffer.alloc(encoded.length + 2, 0x7d);
  expectShort(() => codec.encodeInto(tight, w, h, dest.subarray(1, -2), opts), encoded.length);
  assert.ok(dest.every(b => b === 0x7d));
  const view = dest.subarray(1, -1);
  assert.equal(codec.encodeInto(padded, w, h, view, { ...opts, stride }), encoded.length);
  assert.equal(dest[0], 0x7d);
  assert.equal(dest[dest.length - 1], 0x7d);
  assert.deepEqual(Buffer.from(encoded), view);
  const rgba = new Uint8Array(input.length).fill(0xcb);
  const out = rgba.subarray(5, -5);
  expectShort(() => codec.decodeInto(view, out.subarray(1), { stride }), out.length);
  assert.ok(rgba.every(b => b === 0xcb));
  assert.deepEqual(codec.decodeInto(view, out, { stride }), { width: w, height: h });
  const ref = Buffer.from(original);
  for (let y = 0; y < h; ++y)
    ref.set(expected.rgba.subarray(y * row, (y + 1) * row), 5 + y * stride);
  assert.deepEqual(Buffer.from(rgba), ref);
}
assert.deepEqual(input, original);

const file = codec.encode(pixels.buffer, w, h, { lossless: true });
assert.deepEqual(q.encode(pixels, w, h), q.encode(pixels, w, h, { lossless: false, quality: 75, effort: 1 }));
assert.deepEqual(codec.encode(pixels, w, h, { lossless: true, quality: 100, effort: 1 }), file);
assert.notDeepEqual(Buffer.from(q.decode(q.encode(pixels, w, h, { quality: 100 })).rgba), tight);
const output = new ArrayBuffer(pixels.length);
q.decodeInto(Uint8Array.from(file).buffer, output);
assert.deepEqual(Buffer.from(output), tight);
const mapping = Uint8Array.from({ length: 256 }, (_, i) => 255 - i);
for (const extra of [{ alphaLut: mapping }, { alphaLevels: 2 }, {}]) {
  const { rgba } = codec.decode(codec.encode(pixels, w, h, extra));
  for (let i = 3; i < pixels.length; i += 4) {
    const a = pixels[i];
    assert.equal(rgba[i], extra.alphaLut ? 255 - a : extra.alphaLevels ? (a >= 128 ? 255 : 0) : a);
  }
}
assert.deepEqual(Buffer.from(pixels), tight);
for (const options of [{ threads: -1 }, { threads: 17 }, { threads: 1.1 },
  { maxPixels: 0 }, { cacheLimit: -1 }, { maxInputBytes: 2 ** 53 }]) {
  assert.throws(() => new q.Codec(options), RangeError);
}
for (const limit of [{ maxPixels: w * h - 1 }, { maxInputBytes: file.length - 1 },
  { maxWorkspaceBytes: 1 }]) {
  const limited = new q.Codec(limit);
  assert.throws(() => limited.decode(file), { code: "ERR_QUICKWEBP_LIMIT" });
  limited.close();
}
// A few damaged bytes that claim 5000 by 5000 pixels must not reserve room for them.
const damaged = Buffer.from("5249464614000000574542505650384c080000002f87d3e104ffffff", "hex");
const before = process.memoryUsage().arrayBuffers;
assert.throws(() => q.decode(damaged), { code: "ERR_QUICKWEBP_DATA" });
assert(process.memoryUsage().arrayBuffers - before < 2 ** 20);
for (const bad of [0, -1, 1.5, 2 ** 32 + 1, NaN, Infinity, "1"]) {
  assert.throws(() => q.encode(pixels, bad, h), RangeError);
}
for (const opts of [{ lossless: 1 }, { effort: 2 }, { lossless: true, effort: 3 }, { quality: 101 },
  { stride: row - 1 }, { stride: 2 ** 32 }, { lossless: true, alphaLevels: 4 },
  { alphaLevels: 0 }, { alphaLevels: 1 },
  { alphaLut: mapping, alphaLevels: 4 },
  { alphaLut: new Uint8Array(255) }]) {
  assert.throws(() => q.encode(pixels, w, h, opts));
}
for (const bad of [new Uint16Array(8), new DataView(output), new Uint8Array(new SharedArrayBuffer(4))]) {
  assert.throws(() => q.encode(bad, 1, 1), TypeError);
}
assert.throws(() => q.encode(pixels.subarray(1), w, h), RangeError);
assert.throws(() => q.encode(pixels, w, h, { losless: true }), /Unknown option/);
assert.throws(() => new q.Codec({ maxPixel: 1 }), /Unknown option/);
assert.throws(() => q.decodeInto(file, output, { strideBytes: 4 }), /Unknown option/);
assert.throws(() => q.encodeInto(pixels, w, h, pixels), /overlap/);
assert.throws(() => q.decodeInto(file, file), /overlap/);
assert.throws(() => q.decodeInto(file, output, { stride: 1 }), RangeError);
assert.throws(() => q.decode(file.subarray(0, 8)));
assert.throws(() => codec.decode(new Uint8Array(0)));
assert.deepEqual(Buffer.from(codec.decode(file).rgba), tight);
codec.close();
codec.close();
assert.throws(() => codec.info(file), { code: "ERR_QUICKWEBP_CLOSED" });
assert.throws(() => codec.encode(pixels, w, h), { code: "ERR_QUICKWEBP_CLOSED" });

(async () => {
  const { encode, decode } = await import(pathToFileURL(require.resolve(pkg)).href);
  assert.deepEqual(Buffer.from(decode(encode(pixels, w, h, { lossless: true })).rgba), tight);
  console.log("Passed encoding settings, alpha, buffers, limits, lifecycle, CommonJS and ESM", process.versions.bun || process.version);
})().catch(error => { console.error(error); process.exitCode = 1; });

{
  const changed = Uint8Array.from(tight);
  changed.set([255, 0, 7, 0], 24);
  const frames = [{ rgba: tight, duration: 0 }, { rgba: changed, duration: 11 },
    { rgba: changed, duration: 123 }];
  const encoded = q.encodeAnimation(frames, w, h, { loopCount: 7, bgcolor: 0xff102030, lossless: true });
  const result = q.decodeAnimation(encoded);
  assert.deepEqual(result, { width: w, height: h, loopCount: 7, bgcolor: 0xff102030,
    frames: frames.map(({ rgba, duration }) => ({ rgba: Uint8Array.from(rgba), duration })) });
  const animation = q.encodeAnimation(frames, w, h);
  assert.deepEqual(animation, q.encodeAnimation(frames, w, h, { effort: 1 }));
  const lossy = q.decodeAnimation(animation);
  assert.equal(lossy.frames.length, 3);
  assert.equal(lossy.frames[1].rgba[27], 0);
  assert.throws(() => q.decodeAnimation(encoded, { maxFrames: 2 }));
  assert.throws(() => q.decodeAnimation(encoded, { maxTotalPixels: 3 * w * h - 1 }));
  assert.throws(() => q.decodeAnimation(encoded.subarray(0, -1)));
  assert.throws(() => q.decodeAnimation(new Uint8Array(0)), { code: "ERR_QUICKWEBP_DATA" });
  assert.throws(() => q.encodeAnimation([], w, h));
  assert.throws(() => q.encodeAnimation([{ rgba: tight, duration: -1 }], w, h));
  assert.throws(() => q.encodeAnimation([{ rgba: tight.subarray(1), duration: 1 }], w, h));
}
