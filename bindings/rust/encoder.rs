// SPDX-License-Identifier: Apache-2.0
use crate::error::check;
use crate::*;
use alloc::vec::Vec;
use core::ptr::{self, NonNull};

/// Per-image settings for [`Encoder::encode_into`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct EncodeOptions {
    /// Preserve all RGBA bytes, even RGB under transparent pixels.
    pub lossless: bool,
    /// Lossy color quality from 0 to 100. Ignored for lossless output.
    pub quality: u8,
    /// 0 or 1 (default) for lossy. Lossless also accepts 2.
    pub effort: u8,
}

impl Default for EncodeOptions {
    fn default() -> Self {
        Self {
            lossless: false,
            quality: QW_ENCODE_OPTIONS_INIT.quality as u8,
            effort: QW_ENCODE_OPTIONS_INIT.effort as u8,
        }
    }
}

impl From<EncodeOptions> for qw_encode_options {
    fn from(value: EncodeOptions) -> Self {
        Self {
            lossless: value.lossless.into(),
            quality: value.quality.into(),
            effort: value.effort.into(),
        }
    }
}

/// Keep one per thread and reuse it to save the cost of new work buffers.
pub struct Encoder(NonNull<qw_encoder>);

// SAFETY: Each handle owns its workspace. It has no thread affinity and
// access to that workspace requires a unique borrow.
unsafe impl Send for Encoder {}

impl Encoder {
    pub fn new() -> Result<Self, WebpError> {
        // SAFETY: This has no requirements.
        NonNull::new(unsafe { qw_encoder_new() })
            .map(Self)
            .ok_or(WebpError(QW_ERR_OUT_OF_MEMORY))
    }

    /// Zero chooses the worker count automatically. Use one for outer parallelism.
    pub fn set_threads(&mut self, workers: u8) -> Result<(), WebpError> {
        // SAFETY: This handle is live and uniquely borrowed.
        check(unsafe { qw_encoder_set_threads(self.0.as_ptr(), workers.into()) })
    }

    /// Maximum idle workspace retained between calls.
    pub fn set_cache_limit(&mut self, bytes: usize) -> Result<(), WebpError> {
        // SAFETY: This handle is live and uniquely borrowed.
        check(unsafe { qw_encoder_set_cache_limit(self.0.as_ptr(), bytes) })
    }

    /// Copies a lossy alpha map. Pass None to restore the default, exact alpha.
    /// The map remains active across all qualities until explicitly changed.
    pub fn set_alpha_lut(&mut self, table: Option<&[u8; 256]>) -> Result<(), WebpError> {
        let ptr = table.map_or(ptr::null(), |lut| lut.as_ptr());
        // SAFETY: The codec copies exactly 256 bytes before this borrow ends.
        check(unsafe { qw_encoder_set_alpha_lut(self.0.as_ptr(), ptr) })
    }

    /// Select 2 through 256 evenly spaced alpha levels for lossy encoding.
    pub fn set_alpha_levels(&mut self, levels: u16) -> Result<(), WebpError> {
        // SAFETY: This handle is live and uniquely borrowed.
        check(unsafe { qw_encoder_set_alpha_levels(self.0.as_ptr(), levels.into()) })
    }

    /// Appends one file to `out` and returns its size. A failure leaves the
    /// contents of `out` as they were.
    pub fn encode_into(
        &mut self,
        rgba: &[u8],
        width: u32,
        height: u32,
        options: EncodeOptions,
        out: &mut Vec<u8>,
    ) -> Result<usize, WebpError> {
        let stride = (width as usize)
            .checked_mul(4)
            .ok_or(WebpError(QW_ERR_DIMENSIONS))?;
        if stride.checked_mul(height as usize) != Some(rgba.len()) {
            return Err(WebpError(QW_ERR_INVALID_ARG));
        }
        let (Ok(width), Ok(height)) = (c_int::try_from(width), c_int::try_from(height)) else {
            return Err(WebpError(QW_ERR_DIMENSIONS));
        };
        let options = qw_encode_options::from(options);
        let out: *mut Vec<u8> = out;
        let mut written = 0;
        // SAFETY: The encoder is live and borrowed for the whole call. The
        // length check above covers every pixel. `reserve` receives the
        // vector, which nothing else touches until the call returns.
        let status = unsafe {
            qw_encoder_encode_to(
                self.0.as_ptr(),
                rgba.as_ptr(),
                width,
                height,
                stride,
                &options,
                Some(reserve),
                out.cast(),
                &mut written,
            )
        };
        check(status)?;
        // SAFETY: `reserve` made room for `written` bytes after the current
        // length and the encoder has filled all of them.
        unsafe {
            let out = &mut *out;
            out.set_len(out.len() + written);
        }
        Ok(written)
    }
}

impl Drop for Encoder {
    fn drop(&mut self) {
        // SAFETY: The encoder came from `qw_encoder_new` and is freed once.
        unsafe { qw_encoder_free(self.0.as_ptr()) }
    }
}

/// Gives the encoder the unused capacity of a `Vec<u8>`.
unsafe extern "C" fn reserve(context: *mut c_void, bytes: usize) -> *mut u8 {
    // SAFETY: `encode_into` passes a vector that is not borrowed elsewhere.
    let out = unsafe { &mut *context.cast::<Vec<u8>>() };
    if out.try_reserve_exact(bytes).is_err() {
        return ptr::null_mut();
    }
    out.spare_capacity_mut().as_mut_ptr().cast()
}

/// Encode packed RGBA into a new WebP buffer. Reuse an [`Encoder`] for multiple images.
pub fn encode(
    rgba: &[u8],
    width: u32,
    height: u32,
    options: EncodeOptions,
) -> Result<Vec<u8>, WebpError> {
    let mut file = Vec::new();
    Encoder::new()?.encode_into(rgba, width, height, options, &mut file)?;
    Ok(file)
}
