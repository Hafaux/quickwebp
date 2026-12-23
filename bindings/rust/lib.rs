//! Raw bindings to [QuickWebP](https://github.com/Hafaux/quickwebp).
//!
//! Names and behavior match `include/quickwebp/wll.h`. Pixels are straight RGBA with
//! eight bits per channel. The `alloc` feature includes a safe `Encoder`
//! and, with `decode`, a safe `Decoder`. Both can append to a `Vec<u8>`.
//!
//! Encoding with a codec whose Cargo feature is off returns
//! [`WLL_ERR_UNSUPPORTED`]. Decoding functions need the `decode` feature.
//!
//! # Safety
//!
//! Every pointer must be valid for the size implied by the other arguments.
//! A context may move between threads but only one call may use it at a time.
//! Release each context with its own free function and each buffer returned
//! by the library with [`wll_free`].

#![no_std]
#![allow(non_camel_case_types)]

use core::ffi::{c_char, c_int, c_void};
use core::marker::{PhantomData, PhantomPinned};

pub const QUICKWEBP_VERSION: &str = "0.5.0";
pub const WLL_MAX_WORKERS: c_int = 16;
pub const WLL_MAX_DIMENSION: c_int = 16384;
pub const WLL_LOSSY_MAX_DIMENSION: c_int = 16383;
pub const WLL_DEFAULT_MAX_PIXELS: usize = 32_000_000;
pub const WLL_DEFAULT_MAX_INPUT_BYTES: usize = 256 << 20;
pub const WLL_DEFAULT_MAX_WORKSPACE_BYTES: usize = 512 << 20;
pub const WLL_DEFAULT_CACHE_LIMIT: usize = 256 << 20;

/// Result of a call. [`wll_status_str`] describes each value.
pub type wll_status = c_int;
pub const WLL_OK: wll_status = 0;
pub const WLL_ERR_INVALID_ARG: wll_status = 1;
pub const WLL_ERR_OUT_OF_MEMORY: wll_status = 2;
/// The file is corrupt or truncated.
pub const WLL_ERR_INVALID_DATA: wll_status = 3;
/// The file or call needs a feature that is missing from this build.
pub const WLL_ERR_UNSUPPORTED: wll_status = 4;
/// A bitstream limit or a configured resource limit was reached.
pub const WLL_ERR_LIMIT: wll_status = 5;
/// The dimensions exceed the limits of the format.
pub const WLL_ERR_DIMENSIONS: wll_status = 6;
/// A VP8 mode or coefficient partition is too large.
pub const WLL_ERR_PARTITION: wll_status = 7;
/// The reserve callback refused to provide storage.
pub const WLL_ERR_OUTPUT: wll_status = 8;

/// Lossless effort for [`wll_encoder_set_level`]. New encoders use this one.
pub const WLL_LEVEL_FAST: c_int = 0;
pub const WLL_LEVEL_HIGH: c_int = 1;
/// The historical name of [`WLL_LEVEL_HIGH`].
pub const WLL_LEVEL_DEFAULT: c_int = WLL_LEVEL_HIGH;
pub const WLL_LEVEL_COMPACT: c_int = 2;

/// Codec choice for [`wll_encoder_encode_to`].
pub type wll_mode = c_int;
/// Uses the current lossless level of the encoder.
pub const WLL_MODE_LOSSLESS: wll_mode = 0;
pub const WLL_MODE_LOSSY: wll_mode = 1;
pub const WLL_MODE_LOSSY_COMPACT: wll_mode = 2;

/// Reusable encoder state.
#[repr(C)]
pub struct wll_encoder {
    _data: [u8; 0],
    _marker: PhantomData<(*mut u8, PhantomPinned)>,
}

/// Reusable decoder state.
#[cfg(feature = "decode")]
#[repr(C)]
pub struct wll_decoder {
    _data: [u8; 0],
    _marker: PhantomData<(*mut u8, PhantomPinned)>,
}

/// Provides output storage once the final file size is known.
///
/// It runs once on the calling thread. Return writable storage for at least
/// `bytes` bytes or null to refuse. The storage must stay valid until the
/// encode call returns and must not overlap the input. The callback must not
/// use the same encoder. A panic in the callback aborts the process.
pub type wll_reserve_fn =
    Option<unsafe extern "C" fn(context: *mut c_void, bytes: usize) -> *mut u8>;

extern "C" {
    /// Returns static text that must not be freed.
    pub fn wll_status_str(status: wll_status) -> *const c_char;

    /// Releases a buffer returned by the library. Accepts null.
    pub fn wll_free(p: *mut c_void);

    /// Reads the dimensions of a file without validating its pixels.
    pub fn wll_get_info(
        data: *const u8,
        size: usize,
        width: *mut c_int,
        height: *mut c_int,
    ) -> wll_status;
}

extern "C" {
    /// Encodes losslessly into a new buffer.
    pub fn wll_encode_rgba(
        rgba: *const u8,
        width: c_int,
        height: c_int,
        stride: usize,
        out: *mut *mut u8,
        out_size: *mut usize,
    ) -> wll_status;

    /// Encodes with VP8 at a quality from 0 to 100 into a new buffer.
    pub fn wll_encode_lossy_rgba(
        rgba: *const u8,
        width: c_int,
        height: c_int,
        stride: usize,
        quality: c_int,
        out: *mut *mut u8,
        out_size: *mut usize,
    ) -> wll_status;

    /// Like [`wll_encode_lossy_rgba`] with more work for a smaller file.
    pub fn wll_encode_lossy_compact_rgba(
        rgba: *const u8,
        width: c_int,
        height: c_int,
        stride: usize,
        quality: c_int,
        out: *mut *mut u8,
        out_size: *mut usize,
    ) -> wll_status;

    /// Returns null if memory runs out.
    pub fn wll_encoder_new() -> *mut wll_encoder;

    /// Accepts null.
    pub fn wll_encoder_free(enc: *mut wll_encoder);

    /// Sets the maximum number of parallel tasks. Zero selects it from the
    /// image size and one stays on the calling thread.
    pub fn wll_encoder_set_threads(enc: *mut wll_encoder, threads: c_int) -> wll_status;

    /// Selects a `WLL_LEVEL` constant for lossless encoding.
    pub fn wll_encoder_set_level(enc: *mut wll_encoder, level: c_int) -> wll_status;

    /// Sets how many bytes of work buffers stay allocated between calls.
    pub fn wll_encoder_set_cache_limit(enc: *mut wll_encoder, bytes: usize) -> wll_status;

    /// Limits lossy alpha to 2 to 256 evenly spaced levels. 256 is exact.
    pub fn wll_encoder_set_alpha_levels(enc: *mut wll_encoder, levels: c_int) -> wll_status;

    /// Copies a table of 256 bytes that maps lossy alpha. Null is exact.
    pub fn wll_encoder_set_alpha_lut(enc: *mut wll_encoder, table: *const u8) -> wll_status;

    /// Like [`wll_encode_rgba`] and reuses the encoder.
    pub fn wll_encoder_encode(
        enc: *mut wll_encoder,
        rgba: *const u8,
        width: c_int,
        height: c_int,
        stride: usize,
        out: *mut *mut u8,
        out_size: *mut usize,
    ) -> wll_status;

    /// Like [`wll_encode_lossy_rgba`] and reuses the encoder.
    pub fn wll_encoder_encode_lossy(
        enc: *mut wll_encoder,
        rgba: *const u8,
        width: c_int,
        height: c_int,
        stride: usize,
        quality: c_int,
        out: *mut *mut u8,
        out_size: *mut usize,
    ) -> wll_status;

    /// Like [`wll_encode_lossy_compact_rgba`] and reuses the encoder.
    pub fn wll_encoder_encode_lossy_compact(
        enc: *mut wll_encoder,
        rgba: *const u8,
        width: c_int,
        height: c_int,
        stride: usize,
        quality: c_int,
        out: *mut *mut u8,
        out_size: *mut usize,
    ) -> wll_status;

    /// Writes the file directly into storage provided by `reserve`.
    ///
    /// On success `written` equals the size passed to `reserve`. On failure
    /// it is zero. Quality must be zero in lossless mode.
    pub fn wll_encoder_encode_to(
        enc: *mut wll_encoder,
        rgba: *const u8,
        width: c_int,
        height: c_int,
        stride: usize,
        mode: wll_mode,
        quality: c_int,
        reserve: wll_reserve_fn,
        context: *mut c_void,
        written: *mut usize,
    ) -> wll_status;
}

#[cfg(feature = "decode")]
extern "C" {
    /// Decodes into a new buffer with the default limits.
    pub fn wll_decode_rgba(
        data: *const u8,
        size: usize,
        rgba: *mut *mut u8,
        width: *mut c_int,
        height: *mut c_int,
    ) -> wll_status;

    /// Returns null if memory runs out.
    pub fn wll_decoder_new() -> *mut wll_decoder;

    /// Accepts null.
    pub fn wll_decoder_free(dec: *mut wll_decoder);

    /// Sets positive limits for each image. `usize::MAX` disables a limit.
    pub fn wll_decoder_set_limits(
        dec: *mut wll_decoder,
        max_pixels: usize,
        max_input_bytes: usize,
        max_workspace_bytes: usize,
    ) -> wll_status;

    /// Sets the maximum number of parallel tasks. Zero selects it from the
    /// image size and one stays on the calling thread.
    pub fn wll_decoder_set_threads(dec: *mut wll_decoder, threads: c_int) -> wll_status;

    /// Sets how many bytes of work buffers stay allocated between calls.
    pub fn wll_decoder_set_cache_limit(dec: *mut wll_decoder, bytes: usize) -> wll_status;

    /// Decodes into a new buffer with the limits of this decoder.
    pub fn wll_decoder_decode_alloc(
        dec: *mut wll_decoder,
        data: *const u8,
        size: usize,
        rgba: *mut *mut u8,
        width: *mut c_int,
        height: *mut c_int,
    ) -> wll_status;

    /// Decodes into caller storage with `height` rows of `stride` bytes.
    ///
    /// The dimensions must match the file. The pixels are unspecified after
    /// a failure.
    pub fn wll_decoder_decode(
        dec: *mut wll_decoder,
        data: *const u8,
        size: usize,
        rgba: *mut u8,
        width: c_int,
        height: c_int,
        stride: usize,
    ) -> wll_status;
}

#[cfg(feature = "alloc")]
extern crate alloc;
#[cfg(feature = "alloc")]
mod encoder;
#[cfg(feature = "alloc")]
pub use encoder::{Encoder, Format};
#[cfg(feature = "alloc")]
mod error;
#[cfg(feature = "alloc")]
pub use error::WebpError;
#[cfg(all(feature = "alloc", feature = "decode"))]
mod decoder;
#[cfg(all(feature = "alloc", feature = "decode"))]
pub use decoder::Decoder;
