// SPDX-License-Identifier: Apache-2.0
"use strict";

const target = `${process.platform}-${process.arch}`;
const native = require(`./prebuilds/${target}/quickwebp.node`);

const defaultEffort = 1;
const codecOptions = new Set(["threads", "maxPixels", "maxInputBytes", "maxWorkspaceBytes", "cacheLimit"]);
const encodeOptions = new Set(["lossless", "quality", "effort", "stride", "alphaLevels", "alphaLut"]);
const animationLimits = new Set(["maxFrames", "maxTotalPixels"]);
const animationOptions = new Set([
  ...animationLimits, "loopCount", "bgcolor", "keyInterval", "quality", "lossless", "effort",
]);
const decodeOptions = new Set(["stride"]);

function options(value, allowed) {
  if (value === undefined) return {};
  if (value === null || typeof value !== "object" || Array.isArray(value)) {
    throw new TypeError("Expected an options object");
  }
  for (const key of Object.keys(value)) {
    if (!allowed.has(key)) throw new TypeError(`Unknown option: ${key}`);
  }
  return value;
}

function write(handle, rgba, width, height, output, settings) {
  const {
    lossless = false, quality = 75, effort = defaultEffort, stride = width * 4, alphaLevels, alphaLut,
  } = options(settings, encodeOptions);
  if (alphaLevels === 0) throw new RangeError("alphaLevels must be between 2 and 256");
  return native.encode(handle, rgba, width, height, stride, lossless, quality,
    effort, alphaLevels === undefined ? 0 : alphaLevels, alphaLut, output);
}

class Codec {
  #handle;

  constructor(settings) {
    const {
      threads = 0, maxPixels = 32_000_000, maxInputBytes = 256 << 20,
      maxWorkspaceBytes = 512 << 20, cacheLimit = 64 << 20,
    } = options(settings, codecOptions);
    this.#handle = native.create(threads, maxPixels, maxInputBytes, maxWorkspaceBytes, cacheLimit);
  }

  encode(rgba, width, height, settings) {
    return write(this.#handle, rgba, width, height, undefined, settings);
  }

  encodeInto(rgba, width, height, output, settings) {
    if (output === undefined) throw new TypeError("Expected an output buffer");
    return write(this.#handle, rgba, width, height, output, settings);
  }

  encodeAnimation(frames, width, height, settings) {
    const {
      loopCount = 0, bgcolor = 0, lossless = false, quality = 75, effort = defaultEffort,
      keyInterval = 64, maxFrames = 10_000, maxTotalPixels = 256_000_000,
    } = options(settings, animationOptions);
    return native.encodeAnimation(this.#handle, frames, width, height, loopCount, bgcolor,
      lossless, quality, effort, keyInterval, maxFrames, maxTotalPixels);
  }

  decodeAnimation(data, settings) {
    const { maxFrames = 10_000, maxTotalPixels = 256_000_000 } = options(settings, animationLimits);
    return native.decodeAnimation(this.#handle, data, maxFrames, maxTotalPixels);
  }

  info(data) {
    return native.decode(this.#handle, data, 0, undefined, undefined);
  }

  decode(data) {
    return native.decode(this.#handle, data, 1, undefined, undefined);
  }

  decodeInto(data, output, settings) {
    return native.decode(this.#handle, data, 2, output, options(settings, decodeOptions).stride);
  }

  close() {
    native.close(this.#handle);
  }
}

// Each JavaScript worker loads its own module. One-off calls release scratch
// buffers immediately. An explicit Codec can keep them for the next image.
const once = new Codec({ cacheLimit: 0 });
exports.Codec = Codec;
exports.encode = once.encode.bind(once);
exports.encodeInto = once.encodeInto.bind(once);
exports.info = once.info.bind(once);
exports.decode = once.decode.bind(once);
exports.decodeInto = once.decodeInto.bind(once);
exports.encodeAnimation = once.encodeAnimation.bind(once);
exports.decodeAnimation = once.decodeAnimation.bind(once);
