// SPDX-License-Identifier: Apache-2.0
use crate::error::check;
use crate::*;
use alloc::vec::Vec;
use core::{ptr, slice};

/// A zero-based rectangle in the canvas. Offsets must be even.
#[derive(Clone, Copy, Debug, Default)]
pub struct Placement {
    pub x: u32,
    pub y: u32,
    pub duration_ms: u32,
    pub dispose: bool,
    pub replace: bool,
}

/// An encoded frame, before compositing.
#[derive(Debug)]
pub struct Frame<'a> {
    pub placement: Placement,
    pub width: u32,
    pub height: u32,
    pub lossless: bool,
    pub has_alpha: bool,
    pub fragment: &'a [u8],
}

/// The native buffer is always released, including on allocation failure.
fn file(call: impl FnOnce(*mut *mut u8, *mut usize) -> qw_status) -> Result<Vec<u8>, WebpError> {
    let mut p = ptr::null_mut();
    let mut n = 0;
    check(call(&mut p, &mut n))?;
    let mut v = Vec::new();
    let reserved = v.try_reserve_exact(n);
    // SAFETY: Both callers return an owned file of exactly n bytes on success.
    unsafe {
        if reserved.is_ok() {
            v.extend_from_slice(slice::from_raw_parts(p, n));
        }
        qw_free(p.cast());
    }
    reserved.map_err(|_| WebpError(QW_ERR_OUT_OF_MEMORY))?;
    Ok(v)
}

/// A file index and sequential player borrowing the compressed input.
pub struct Animation<'a> {
    handle: *mut qw_animation,
    _input: PhantomData<&'a [u8]>,
    #[cfg(feature = "decode")]
    next: usize,
}
// SAFETY: The input is immutable and playback needs exclusive access.
unsafe impl Send for Animation<'_> {}
impl<'a> Animation<'a> {
    pub fn new(data: &'a [u8]) -> Result<Self, WebpError> {
        Self::with_limits(data, Default::default())
    }
    pub fn with_limits(data: &'a [u8], limits: qw_anim_limits) -> Result<Self, WebpError> {
        let mut handle = ptr::null_mut();
        // SAFETY: PhantomData keeps the entire input borrowed until Drop.
        check(unsafe { qw_animation_open(data.as_ptr(), data.len(), &limits, &mut handle) })?;
        Ok(Self {
            handle,
            _input: PhantomData,
            #[cfg(feature = "decode")]
            next: 0,
        })
    }
    pub fn info(&self) -> qw_anim_info {
        // SAFETY: A successful open always has an info record.
        unsafe { *qw_animation_info(self.handle) }
    }
    pub fn frame(&self, index: usize) -> Option<Frame<'a>> {
        // SAFETY: The record is live for this call and its bytes point into the borrowed input.
        let f = unsafe { qw_animation_frame(self.handle, index).as_ref() }?;
        Some(Frame {
            placement: Placement {
                x: f.x as _,
                y: f.y as _,
                duration_ms: f.duration_ms as _,
                dispose: f.dispose != 0,
                replace: f.replace != 0,
            },
            width: f.width as _,
            height: f.height as _,
            lossless: f.lossless != 0,
            has_alpha: f.has_alpha != 0,
            fragment: unsafe { slice::from_raw_parts(f.fragment, f.size) },
        })
    }
    pub fn chunk(&self, tag: &[u8; 4]) -> Option<&'a [u8]> {
        let mut n = 0;
        // SAFETY: The returned view points into data, with the length supplied by the parser.
        let p = unsafe { qw_animation_chunk(self.handle, tag.as_ptr().cast(), &mut n) };
        if p.is_null() {
            None
        } else {
            Some(unsafe { slice::from_raw_parts(p, n) })
        }
    }
    pub fn extract(&self, index: usize) -> Result<Vec<u8>, WebpError> {
        // SAFETY: The output slots are writable and the index is checked by C.
        file(|p, n| unsafe { qw_animation_extract(self.handle, index, p, n) })
    }
    #[cfg(feature = "decode")]
    pub fn set_threads(&mut self, threads: u8) -> Result<(), WebpError> {
        // SAFETY: The handle is uniquely borrowed.
        check(unsafe { qw_animation_set_threads(self.handle, threads.into()) })
    }
    /// The displayed RGBA canvas and its cumulative end time in milliseconds.
    #[cfg(feature = "decode")]
    pub fn next_frame(&mut self) -> Result<Option<(&[u8], u64)>, WebpError> {
        let info = self.info();
        if self.next == info.frame_count {
            return Ok(None);
        }
        let mut pixels = ptr::null();
        let mut end = 0;
        // SAFETY: The exclusive borrow prevents next, reset or drop while this slice is live.
        check(unsafe { qw_animation_next(self.handle, &mut pixels, &mut end) })?;
        self.next += 1;
        let size = 4 * info.width as usize * info.height as usize;
        Ok(Some((unsafe { slice::from_raw_parts(pixels, size) }, end)))
    }
    #[cfg(feature = "decode")]
    pub fn reset(&mut self) {
        // SAFETY: Playback is exclusively borrowed.
        unsafe { qw_animation_reset(self.handle) }
        self.next = 0;
    }
}
impl Drop for Animation<'_> {
    fn drop(&mut self) {
        // SAFETY: The handle was created by open and has one owner.
        unsafe { qw_animation_free(self.handle) }
    }
}

/// A sequence of full RGBA canvases or compressed rectangles.
pub struct AnimationEncoder {
    handle: *mut qw_anim_encoder,
    width: usize,
    height: usize,
}
// SAFETY: The state is owned by this handle and has no thread affinity.
unsafe impl Send for AnimationEncoder {}
impl AnimationEncoder {
    pub fn new(width: u32, height: u32, loops: u16, bgcolor: u32) -> Result<Self, WebpError> {
        Self::with_limits(width, height, loops, bgcolor, Default::default())
    }
    pub fn with_limits(
        width: u32,
        height: u32,
        loops: u16,
        bgcolor: u32,
        limits: qw_anim_limits,
    ) -> Result<Self, WebpError> {
        let mut handle = ptr::null_mut();
        // SAFETY: Limits are copied and C validates all dimensions before returning.
        check(unsafe {
            qw_anim_encoder_new(
                width as _,
                height as _,
                loops.into(),
                bgcolor,
                &limits,
                &mut handle,
            )
        })?;
        Ok(Self {
            handle,
            width: width as _,
            height: height as _,
        })
    }
    pub fn set_threads(&mut self, threads: u8) -> Result<(), WebpError> {
        // SAFETY: The handle is uniquely borrowed.
        check(unsafe { qw_anim_encoder_set_threads(self.handle, threads.into()) })
    }
    pub fn set_key_interval(&mut self, interval: usize) -> Result<(), WebpError> {
        // SAFETY: The handle is uniquely borrowed.
        check(unsafe { qw_anim_encoder_set_key_interval(self.handle, interval) })
    }
    pub fn set_chunk(&mut self, tag: &[u8; 4], data: &[u8]) -> Result<(), WebpError> {
        // SAFETY: Both slices are copied during this call.
        check(unsafe {
            qw_anim_encoder_set_chunk(self.handle, tag.as_ptr().cast(), data.as_ptr(), data.len())
        })
    }
    pub fn add(
        &mut self,
        rgba: &[u8],
        duration_ms: u32,
        options: EncodeOptions,
    ) -> Result<(), WebpError> {
        if self.width * self.height * 4 != rgba.len() {
            return Err(WebpError(QW_ERR_INVALID_ARG));
        }
        // SAFETY: The length is checked above. No pixels are borrowed after return.
        check(unsafe {
            qw_anim_encoder_add(
                self.handle,
                rgba.as_ptr(),
                self.width * 4,
                duration_ms as _,
                &options.into(),
            )
        })
    }
    pub fn push(&mut self, image: &[u8], placement: Placement) -> Result<(), WebpError> {
        // SAFETY: The image is copied during this call.
        check(unsafe {
            qw_anim_encoder_push(
                self.handle,
                image.as_ptr(),
                image.len(),
                placement.x as _,
                placement.y as _,
                placement.duration_ms as _,
                placement.dispose.into(),
                placement.replace.into(),
            )
        })
    }
    pub fn assemble(&self) -> Result<Vec<u8>, WebpError> {
        // SAFETY: The output slots are writable and the encoder remains live.
        file(|p, n| unsafe { qw_anim_encoder_assemble(self.handle, p, n) })
    }
}
impl Drop for AnimationEncoder {
    fn drop(&mut self) {
        // SAFETY: The encoder has exactly one owner.
        unsafe { qw_anim_encoder_free(self.handle) }
    }
}
