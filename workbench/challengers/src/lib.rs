// Local benchmark adapters only. Buffers and dimensions are supplied by bench.py.
use image_webp::{ColorType, WebPDecoder, WebPEncoder};
use std::{io::Cursor, slice};
use zenwebp::{DecodeConfig, DecodeRequest, EncodeRequest, LosslessConfig, PixelLayout};

#[no_mangle]
pub unsafe extern "C" fn encode_image(
    _: usize,
    mode: i32,
    rgba: *const u8,
    w: u32,
    h: u32,
    out: *mut *mut u8,
) -> usize {
    let src = slice::from_raw_parts(rgba, (w * h * 4) as usize);
    let bytes = if mode >= 1024 {
        let config = zenwebp::LossyConfig::new()
            .with_quality((mode & 127) as f32)
            .with_method(((mode >> 7) & 7) as u8);
        let Ok(b) = EncodeRequest::lossy(&config, src, PixelLayout::Rgba8, w, h).encode() else {
            return 0;
        };
        b
    } else if mode == 0 {
        let config = LosslessConfig::new()
            .with_method(0)
            .with_quality(0.0)
            .with_exact(true);
        let Ok(b) = EncodeRequest::lossless(&config, src, PixelLayout::Rgba8, w, h).encode() else {
            return 0;
        };
        b
    } else {
        let mut b = Vec::new();
        if WebPEncoder::new(&mut b)
            .encode(src, w, h, ColorType::Rgba8)
            .is_err()
        {
            return 0;
        }
        b
    };
    let n = bytes.len();
    *out = Box::into_raw(Box::new(bytes)) as *mut u8;
    n
}

#[no_mangle]
pub unsafe extern "C" fn payload(out: *mut Vec<u8>) -> *const u8 {
    (*out).as_ptr()
}

#[no_mangle]
pub unsafe extern "C" fn release_image(_: i32, out: *mut Vec<u8>) {
    drop(Box::from_raw(out));
}

#[no_mangle]
pub unsafe extern "C" fn decode_image(
    _: usize,
    mode: i32,
    data: *const u8,
    n: usize,
    w: u32,
    h: u32,
    out: *mut u8,
) -> i32 {
    let src = slice::from_raw_parts(data, n);
    let dst = slice::from_raw_parts_mut(out, (w * h * 4) as usize);
    if mode == 0 {
        return (DecodeRequest::new(&DecodeConfig::default(), src)
            .decode_rgba_into(dst)
            .ok()
            == Some((w, h))) as i32;
    }
    // Both crates expose RGB for opaque images. Include the same in-place
    // RGB to RGBA conversion in both timings.
    let pixels = (w * h) as usize;
    macro_rules! read {
        ($result:expr) => {{
            let Ok(mut decoder) = $result else {
                return 0;
            };
            if decoder.dimensions() != (w, h) {
                return 0;
            }
            if decoder.has_alpha() {
                return decoder.read_image(dst).is_ok() as i32;
            }
            if decoder.read_image(&mut dst[..3 * pixels]).is_err() {
                return 0;
            }
        }};
    }
    if mode == 2 {
        read!(rusty_webp::WebPDecoder::new(Cursor::new(src)));
    } else {
        read!(WebPDecoder::new(Cursor::new(src)));
    }
    #[cfg(target_arch = "aarch64")]
    let pixels = {
        use std::arch::aarch64::*;
        let mut i = pixels;
        let out = dst.as_mut_ptr();
        while i >= 16 {
            i -= 16;
            let rgb = vld3q_u8(out.add(i * 3));
            let rgba = uint8x16x4_t(rgb.0, rgb.1, rgb.2, vdupq_n_u8(255));
            vst4q_u8(out.add(i * 4), rgba);
        }
        i
    };
    for i in (0..pixels).rev() {
        dst.copy_within(3 * i..3 * i + 3, 4 * i);
        dst[4 * i + 3] = 255;
    }
    1
}

#[no_mangle]
pub extern "C" fn create(_: i32) -> usize {
    1
}
#[no_mangle]
pub extern "C" fn destroy(_: usize) {}
