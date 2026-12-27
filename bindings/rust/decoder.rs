// SPDX-License-Identifier: Apache-2.0
use crate::error::check;
use crate::*;
use alloc::vec::Vec;
use core::ptr::NonNull;

/// Reusable decoder for a still WebP image. The default limits apply
/// until changed with [`set_limits`](Self::set_limits).
pub struct Decoder {
    handle: NonNull<qw_decoder>,
    max_pixels: usize,
    max_input: usize,
}

// SAFETY: Each handle owns its cache, has no thread affinity, and
// decoding and configuration both require exclusive access.
unsafe impl Send for Decoder {}

impl Decoder {
    pub fn new() -> Result<Self, WebpError> {
        // SAFETY: Construction has no preconditions.
        let handle =
            NonNull::new(unsafe { qw_decoder_new() }).ok_or(WebpError(QW_ERR_OUT_OF_MEMORY))?;
        Ok(Self {
            handle,
            max_pixels: QW_DEFAULT_MAX_PIXELS,
            max_input: QW_DEFAULT_MAX_INPUT_BYTES,
        })
    }

    /// Zero selects automatic scheduling. One uses only the calling thread.
    pub fn set_threads(&mut self, workers: u8) -> Result<(), WebpError> {
        // SAFETY: This decoder is live and exclusively borrowed.
        check(unsafe { qw_decoder_set_threads(self.handle.as_ptr(), workers.into()) })
    }

    /// Maximum idle workspace retained between calls.
    pub fn set_cache_limit(&mut self, bytes: usize) -> Result<(), WebpError> {
        // SAFETY: This decoder is live and exclusively borrowed.
        check(unsafe { qw_decoder_set_cache_limit(self.handle.as_ptr(), bytes) })
    }

    /// Set positive limits for each image. Workspace excludes the input
    /// and output buffers. An invalid setting leaves all limits unchanged.
    pub fn set_limits(
        &mut self,
        max_pixels: usize,
        max_input_bytes: usize,
        max_workspace_bytes: usize,
    ) -> Result<(), WebpError> {
        // SAFETY: This decoder is live and exclusively borrowed.
        check(unsafe {
            qw_decoder_set_limits(
                self.handle.as_ptr(),
                max_pixels,
                max_input_bytes,
                max_workspace_bytes,
            )
        })?;
        // Check these before reserving any space in the caller's vector.
        self.max_pixels = max_pixels;
        self.max_input = max_input_bytes;
        Ok(())
    }

    /// Read the dimensions within the input and pixel limits. This
    /// checks the headers only. A complete decode can still fail.
    pub fn dimensions(&self, data: &[u8]) -> Result<(u32, u32), WebpError> {
        if data.len() > self.max_input {
            return Err(WebpError(QW_ERR_LIMIT));
        }
        let (mut width, mut height) = (0, 0);
        // SAFETY: The input and both result pointers are valid through return.
        check(unsafe { qw_get_info(data.as_ptr(), data.len(), &mut width, &mut height) })?;
        // The C header parser returns dimensions in 1..=16384.
        if (width as usize) * (height as usize) > self.max_pixels {
            return Err(WebpError(QW_ERR_LIMIT));
        }
        Ok((width as u32, height as u32))
    }

    /// Append packed RGBA8 and return the width and height. On failure,
    /// the vector's length and existing contents stay unchanged.
    pub fn decode_into(
        &mut self,
        data: &[u8],
        rgba: &mut Vec<u8>,
    ) -> Result<(u32, u32), WebpError> {
        let (width, height) = self.dimensions(data)?;
        // A few damaged bytes can claim a large image.
        // SAFETY: The input is valid through return, and both results are optional.
        check(unsafe {
            qw_decoder_check(
                self.handle.as_ptr(),
                data.as_ptr(),
                data.len(),
                core::ptr::null_mut(),
                core::ptr::null_mut(),
            )
        })?;
        let stride = width as usize * 4;
        let size = stride * height as usize;
        rgba.try_reserve_exact(size)
            .map_err(|_| WebpError(QW_ERR_OUT_OF_MEMORY))?;
        let dst = rgba.spare_capacity_mut().as_mut_ptr().cast();
        // SAFETY: The output has room for all rows, does not overlap the
        // input, and is exclusively borrowed for the synchronous decode.
        check(unsafe {
            qw_decoder_decode(
                self.handle.as_ptr(),
                data.as_ptr(),
                data.len(),
                dst,
                width as c_int,
                height as c_int,
                stride,
            )
        })?;
        // SAFETY: A successful packed decode initializes every output byte.
        unsafe { rgba.set_len(rgba.len() + size) };
        Ok((width, height))
    }

    /// Decode directly into an existing image or a rectangular region of
    /// a larger surface. Stride is in bytes. Padding is left untouched.
    /// On failure the pixels in the requested region are unspecified.
    pub fn decode_strided(
        &mut self,
        data: &[u8],
        width: u32,
        height: u32,
        stride: usize,
        rgba: &mut [u8],
    ) -> Result<(), WebpError> {
        if width == 0 || height == 0 || width.max(height) > QW_MAX_DIMENSION as u32 {
            return Err(WebpError(QW_ERR_DIMENSIONS));
        }
        let row = width as usize * 4;
        let bytes = stride
            .checked_mul(height as usize - 1)
            .and_then(|n| n.checked_add(row));
        if stride < row || !matches!(bytes, Some(n) if n <= rgba.len()) {
            return Err(WebpError(QW_ERR_INVALID_ARG));
        }
        // SAFETY: Every row fits even when the last one has no trailing
        // padding. The native call checks the image dimensions before writing.
        check(unsafe {
            qw_decoder_decode(
                self.handle.as_ptr(),
                data.as_ptr(),
                data.len(),
                rgba.as_mut_ptr(),
                width as c_int,
                height as c_int,
                stride,
            )
        })
    }
}

impl Drop for Decoder {
    fn drop(&mut self) {
        // SAFETY: The handle came from qw_decoder_new and is freed once.
        unsafe { qw_decoder_free(self.handle.as_ptr()) }
    }
}

/// Decode a still WebP into its width, height and packed RGBA pixels.
pub fn decode(data: &[u8]) -> Result<(u32, u32, Vec<u8>), WebpError> {
    let mut pixels = Vec::new();
    let (width, height) = Decoder::new()?.decode_into(data, &mut pixels)?;
    Ok((width, height, pixels))
}
