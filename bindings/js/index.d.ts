// SPDX-License-Identifier: Apache-2.0
/** An unshared byte buffer. Node.js and Bun Buffer instances are accepted. */
export type Bytes = Uint8Array | Uint8ClampedArray | ArrayBuffer;

export interface CodecOptions {
  /** 0 selects automatically. Use 1 when parallelizing across images. */
  threads?: number;
  maxPixels?: number;
  maxInputBytes?: number;
  maxWorkspaceBytes?: number;
  /** Maximum retained scratch space per encoder and decoder, in bytes. */
  cacheLimit?: number;
}

export type EncodeOptions = { stride?: number; quality?: number } & (
  | { lossless: true; effort?: 0 | 1 | 2; alphaLevels?: never; alphaLut?: never }
  | ({ lossless?: false; effort?: 0 | 1 } & (
      | { alphaLevels?: number; alphaLut?: never }
      | { alphaLevels?: never; alphaLut: Bytes }
    ))
);

export interface Dimensions {
  width: number;
  height: number;
}

export interface Image extends Dimensions {
  /** Straight RGBA8, four bytes per pixel, without row padding. */
  rgba: Uint8Array;
}

export interface AnimationLimits {
  maxFrames?: number;
  /** Sum of the displayed canvas areas, including unchanged pixels. */
  maxTotalPixels?: number;
}

export type AnimationOptions = AnimationLimits & {
  /** 0 (default) repeats forever. */
  loopCount?: number;
  /** Packed 0xAARRGGBB. */
  bgcolor?: number;
  /** Frames between full canvases, 64 by default. 0 stores only the first in full. */
  keyInterval?: number;
  quality?: number;
} & ({ lossless: true; effort?: 0 | 1 | 2 } | { lossless?: false; effort?: 0 | 1 });

export interface AnimationFrame<T extends Bytes = Uint8Array> {
  rgba: T;
  /** Display time in milliseconds. */
  duration: number;
}

export interface Animation extends Dimensions {
  loopCount: number;
  bgcolor: number;
  frames: AnimationFrame[];
}

export class Codec {
  constructor(options?: CodecOptions);
  encode(rgba: Bytes, width: number, height: number, options?: EncodeOptions): Uint8Array;
  /** Returns bytes written. On insufficient capacity, the error has a required byte count. */
  encodeInto(rgba: Bytes, width: number, height: number, output: Bytes, options?: EncodeOptions): number;
  /** Read dimensions without validating all compressed pixels. */
  info(data: Bytes): Dimensions;
  decode(data: Bytes): Image;
  decodeInto(data: Bytes, output: Bytes, options?: { stride?: number }): Dimensions;
  encodeAnimation(frames: readonly AnimationFrame<Bytes>[], width: number, height: number,
                  options?: AnimationOptions): Uint8Array;
  decodeAnimation(data: Bytes, options?: AnimationLimits): Animation;
  close(): void;
}

export const encode: Codec["encode"];
export const encodeInto: Codec["encodeInto"];
export const info: Codec["info"];
export const decode: Codec["decode"];
export const decodeInto: Codec["decodeInto"];
export const encodeAnimation: Codec["encodeAnimation"];
export const decodeAnimation: Codec["decodeAnimation"];
