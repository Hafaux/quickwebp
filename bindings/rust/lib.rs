//! Raw bindings to [QuickWebP](https://github.com/Hafaux/quickwebp).
//!
//! Names and behavior match `include/webp/quickwebp.h`. Pixels are straight RGBA with
//! eight bits per channel. The `alloc` feature includes a safe `Encoder`
//! and, with `decode`, a safe `Decoder`. Both can append to a `Vec<u8>`.
//!
//! Encoding with a codec whose Cargo feature is off returns
//! [`QW_ERR_UNSUPPORTED`]. Decoding functions need the `decode` feature.
//!
//! # Safety
//!
//! Every pointer must be valid for the size implied by the other arguments.
//! A context may move between threads but only one call may use it at a time.
//! Release each context with its own free function and each buffer returned
//! by the library with [`qw_free`].

#![no_std]
#![allow(non_camel_case_types)]

use core::ffi::{c_char, c_int, c_void};
use core::marker::{PhantomData, PhantomPinned};

pub const QUICKWEBP_VERSION: &str = "0.7.1";
pub const QW_MAX_WORKERS: c_int = 16;
pub const QW_MAX_DIMENSION: c_int = 16384;
pub const QW_LOSSY_MAX_DIMENSION: c_int = 16383;
pub const QW_DEFAULT_MAX_PIXELS: usize = 32_000_000;
pub const QW_DEFAULT_MAX_INPUT_BYTES: usize = 256 << 20;
pub const QW_DEFAULT_MAX_WORKSPACE_BYTES: usize = 512 << 20;
pub const QW_DEFAULT_CACHE_LIMIT: usize = 64 << 20;

/// Result of a call. [`qw_status_str`] describes each value.
pub type qw_status = c_int;
pub const QW_OK: qw_status = 0;
pub const QW_ERR_INVALID_ARG: qw_status = 1;
pub const QW_ERR_OUT_OF_MEMORY: qw_status = 2;
/// The file is corrupt or truncated.
pub const QW_ERR_INVALID_DATA: qw_status = 3;
/// The file or call needs a feature that is missing from this build.
pub const QW_ERR_UNSUPPORTED: qw_status = 4;
/// A bitstream limit or a configured resource limit was reached.
pub const QW_ERR_LIMIT: qw_status = 5;
/// The dimensions exceed the limits of the format.
pub const QW_ERR_DIMENSIONS: qw_status = 6;
/// A VP8 mode or coefficient partition is too large.
pub const QW_ERR_PARTITION: qw_status = 7;
/// The reserve callback refused to provide storage.
pub const QW_ERR_OUTPUT: qw_status = 8;

/// Per-image encoding settings shared by all three C entry points.
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct qw_encode_options {
    pub lossless: c_int,
    pub quality: c_int,
    pub effort: c_int,
}

pub const QW_ENCODE_OPTIONS_INIT: qw_encode_options = qw_encode_options {
    lossless: 0,
    quality: 75,
    effort: 1,
};

impl Default for qw_encode_options {
    fn default() -> Self {
        QW_ENCODE_OPTIONS_INIT
    }
}

/// Reusable encoder state.
#[repr(C)]
pub struct qw_encoder {
    _data: [u8; 0],
    _marker: PhantomData<(*mut u8, PhantomPinned)>,
}

/// Reusable decoder state.
#[cfg(feature = "decode")]
#[repr(C)]
pub struct qw_decoder {
    _data: [u8; 0],
    _marker: PhantomData<(*mut u8, PhantomPinned)>,
}

/// Provides output storage once the final file size is known.
///
/// It runs once on the calling thread. Return writable storage for at least
/// `bytes` bytes or null to refuse. The storage must stay valid until the
/// encode call returns and must not overlap the input. The callback must not
/// use the same encoder. A panic in the callback aborts the process.
pub type qw_reserve_fn =
    Option<unsafe extern "C" fn(context: *mut c_void, bytes: usize) -> *mut u8>;

extern "C" {
    /// Returns static text that must not be freed.
    pub fn qw_status_str(status: qw_status) -> *const c_char;

    /// Releases a buffer returned by the library. Accepts null.
    pub fn qw_free(p: *mut c_void);

    /// Reads the dimensions of a file without validating its pixels.
    pub fn qw_get_info(
        data: *const u8,
        size: usize,
        width: *mut c_int,
        height: *mut c_int,
    ) -> qw_status;
}

extern "C" {
    /// Returns null if memory runs out.
    pub fn qw_encoder_new() -> *mut qw_encoder;

    /// Accepts null.
    pub fn qw_encoder_free(enc: *mut qw_encoder);

    /// Sets the maximum number of parallel tasks. Zero selects it from the
    /// image size and one stays on the calling thread.
    pub fn qw_encoder_set_threads(enc: *mut qw_encoder, threads: c_int) -> qw_status;

    /// Sets how many bytes of work buffers stay allocated between calls.
    pub fn qw_encoder_set_cache_limit(enc: *mut qw_encoder, bytes: usize) -> qw_status;

    /// Limits lossy alpha to 2 to 256 evenly spaced levels. 256 is exact.
    pub fn qw_encoder_set_alpha_levels(enc: *mut qw_encoder, levels: c_int) -> qw_status;

    /// Copies a table of 256 bytes that maps lossy alpha. Null is exact.
    pub fn qw_encoder_set_alpha_lut(enc: *mut qw_encoder, table: *const u8) -> qw_status;

    /// Encodes into a new buffer. Null options select lossy quality 75 and effort 1.
    pub fn qw_encoder_encode(
        enc: *mut qw_encoder,
        rgba: *const u8,
        width: c_int,
        height: c_int,
        stride: usize,
        options: *const qw_encode_options,
        out: *mut *mut u8,
        out_size: *mut usize,
    ) -> qw_status;

    /// Writes the file directly into storage provided by `reserve`.
    ///
    /// On success `written` equals the size passed to `reserve`. On failure
    /// it is zero.
    pub fn qw_encoder_encode_to(
        enc: *mut qw_encoder,
        rgba: *const u8,
        width: c_int,
        height: c_int,
        stride: usize,
        options: *const qw_encode_options,
        reserve: qw_reserve_fn,
        context: *mut c_void,
        written: *mut usize,
    ) -> qw_status;
}

#[cfg(feature = "decode")]
extern "C" {
    /// Returns null if memory runs out.
    pub fn qw_decoder_new() -> *mut qw_decoder;

    /// Accepts null.
    pub fn qw_decoder_free(dec: *mut qw_decoder);

    /// Sets positive limits for each image. `usize::MAX` disables a limit.
    pub fn qw_decoder_set_limits(
        dec: *mut qw_decoder,
        max_pixels: usize,
        max_input_bytes: usize,
        max_workspace_bytes: usize,
    ) -> qw_status;

    /// Sets the maximum number of parallel tasks. Zero selects it from the
    /// image size and one stays on the calling thread.
    pub fn qw_decoder_set_threads(dec: *mut qw_decoder, threads: c_int) -> qw_status;

    /// Sets how many bytes of work buffers stay allocated between calls.
    pub fn qw_decoder_set_cache_limit(dec: *mut qw_decoder, bytes: usize) -> qw_status;

    /// Checks the limits, and the headers of a file that claims many pixels.
    /// The dimensions may be null.
    pub fn qw_decoder_check(
        dec: *mut qw_decoder,
        data: *const u8,
        size: usize,
        width: *mut c_int,
        height: *mut c_int,
    ) -> qw_status;

    /// Decodes into a new buffer with the limits of this decoder.
    pub fn qw_decoder_decode_alloc(
        dec: *mut qw_decoder,
        data: *const u8,
        size: usize,
        rgba: *mut *mut u8,
        width: *mut c_int,
        height: *mut c_int,
    ) -> qw_status;

    /// Decodes into caller storage with `height` rows of `stride` bytes.
    ///
    /// The dimensions must match the file. The pixels are unspecified after
    /// a failure.
    pub fn qw_decoder_decode(
        dec: *mut qw_decoder,
        data: *const u8,
        size: usize,
        rgba: *mut u8,
        width: c_int,
        height: c_int,
        stride: usize,
    ) -> qw_status;
}

#[cfg(feature = "alloc")]
extern crate alloc;
#[cfg(feature = "alloc")]
mod encoder;
#[cfg(feature = "alloc")]
pub use encoder::{encode, EncodeOptions, Encoder};
#[cfg(feature = "alloc")]
mod error;
#[cfg(feature = "alloc")]
pub use error::WebpError;
#[cfg(all(feature = "alloc", feature = "decode"))]
mod decoder;
#[cfg(all(feature = "alloc", feature = "decode"))]
pub use decoder::{decode, Decoder};

pub const QW_DEFAULT_MAX_FRAMES: usize = 10000;
pub const QW_DEFAULT_MAX_TOTAL_PIXELS: usize = 256_000_000;

#[repr(C)]
pub struct qw_animation {
    _data: [u8; 0],
    _marker: PhantomData<(*mut u8, PhantomPinned)>,
}
#[repr(C)]
pub struct qw_anim_encoder {
    _data: [u8; 0],
    _marker: PhantomData<(*mut u8, PhantomPinned)>,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct qw_anim_limits {
    pub pixels: usize,
    pub input_bytes: usize,
    pub workspace_bytes: usize,
    pub frames: usize,
    pub total_pixels: usize,
}
pub const QW_ANIM_LIMITS_INIT: qw_anim_limits = qw_anim_limits {
    pixels: QW_DEFAULT_MAX_PIXELS,
    input_bytes: QW_DEFAULT_MAX_INPUT_BYTES,
    workspace_bytes: QW_DEFAULT_MAX_WORKSPACE_BYTES,
    frames: QW_DEFAULT_MAX_FRAMES,
    total_pixels: QW_DEFAULT_MAX_TOTAL_PIXELS,
};
impl Default for qw_anim_limits {
    fn default() -> Self {
        QW_ANIM_LIMITS_INIT
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct qw_anim_info {
    pub width: c_int,
    pub height: c_int,
    pub loop_count: c_int,
    pub bgcolor: u32,
    pub frame_count: usize,
    pub duration_ms: u64,
    pub animated: c_int,
}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct qw_anim_frame {
    pub x: c_int,
    pub y: c_int,
    pub width: c_int,
    pub height: c_int,
    pub duration_ms: c_int,
    pub dispose: c_int,
    pub replace: c_int,
    pub lossless: c_int,
    pub has_alpha: c_int,
    pub fragment: *const u8,
    pub size: usize,
}

extern "C" {
    pub fn qw_animation_open(
        data: *const u8,
        size: usize,
        limits: *const qw_anim_limits,
        out: *mut *mut qw_animation,
    ) -> qw_status;
    pub fn qw_animation_free(a: *mut qw_animation);
    pub fn qw_animation_info(a: *const qw_animation) -> *const qw_anim_info;
    pub fn qw_animation_frame(a: *const qw_animation, index: usize) -> *const qw_anim_frame;
    pub fn qw_animation_chunk(
        a: *const qw_animation,
        tag: *const c_char,
        size: *mut usize,
    ) -> *const u8;
    pub fn qw_animation_extract(
        a: *const qw_animation,
        index: usize,
        out: *mut *mut u8,
        size: *mut usize,
    ) -> qw_status;
    #[cfg(feature = "decode")]
    pub fn qw_animation_set_threads(a: *mut qw_animation, threads: c_int) -> qw_status;
    #[cfg(feature = "decode")]
    pub fn qw_animation_next(
        a: *mut qw_animation,
        rgba: *mut *const u8,
        end_ms: *mut u64,
    ) -> qw_status;
    #[cfg(feature = "decode")]
    pub fn qw_animation_reset(a: *mut qw_animation);
    pub fn qw_anim_encoder_new(
        width: c_int,
        height: c_int,
        loops: c_int,
        bgcolor: u32,
        limits: *const qw_anim_limits,
        out: *mut *mut qw_anim_encoder,
    ) -> qw_status;
    pub fn qw_anim_encoder_free(e: *mut qw_anim_encoder);
    pub fn qw_anim_encoder_set_threads(e: *mut qw_anim_encoder, threads: c_int) -> qw_status;
    pub fn qw_anim_encoder_set_key_interval(
        e: *mut qw_anim_encoder,
        key_interval: usize,
    ) -> qw_status;
    pub fn qw_anim_encoder_set_chunk(
        e: *mut qw_anim_encoder,
        tag: *const c_char,
        data: *const u8,
        size: usize,
    ) -> qw_status;
    pub fn qw_anim_encoder_add(
        e: *mut qw_anim_encoder,
        rgba: *const u8,
        stride: usize,
        duration_ms: c_int,
        options: *const qw_encode_options,
    ) -> qw_status;
    pub fn qw_anim_encoder_push(
        e: *mut qw_anim_encoder,
        data: *const u8,
        size: usize,
        x: c_int,
        y: c_int,
        duration_ms: c_int,
        dispose: c_int,
        replace: c_int,
    ) -> qw_status;
    pub fn qw_anim_encoder_assemble(
        e: *const qw_anim_encoder,
        out: *mut *mut u8,
        size: *mut usize,
    ) -> qw_status;
}
#[cfg(feature = "alloc")]
mod animation;
#[cfg(feature = "alloc")]
pub use animation::{Animation, AnimationEncoder, Frame, Placement};
