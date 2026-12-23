//! CPU comparisons on complete RGBA images. Inputs and outputs are allocated
//! by the caller. Each resizer can keep its own scratch space across calls.

use fast_image_resize::{
    images::{Image, ImageRef},
    FilterType, PixelType, ResizeAlg, ResizeOptions, Resizer,
};
use fast_transpose::{rotate180_rgba, transpose_rgba, FlipMode, FlopMode};
use std::{cell::RefCell, slice};

/// # Safety
/// Both pointers must reference distinct, contiguous arrays of side * side
/// RGBA pixels that remain exclusively available until the call returns.
#[no_mangle]
pub unsafe extern "C" fn rotate_square(
    input: *const u8,
    output: *mut u8,
    side: usize,
    turns: u32,
) -> i32 {
    if input.is_null() || output.is_null() || !(1..=16_384).contains(&side) {
        return 1;
    }
    let stride = side * 4;
    let src = unsafe { slice::from_raw_parts(input, stride * side) };
    let dst = unsafe { slice::from_raw_parts_mut(output, stride * side) };
    let result = match turns {
        1 | 3 => {
            let (flip, flop) = if turns == 1 {
                (FlipMode::Flip, FlopMode::Flop)
            } else {
                (FlipMode::NoFlip, FlopMode::NoFlop)
            };
            transpose_rgba(src, stride, dst, stride, side, side, flip, flop)
        }
        2 => rotate180_rgba(src, stride, dst, stride, side, side),
        _ => return 1,
    };
    i32::from(result.is_err())
}

thread_local! {
    static RESIZER: RefCell<Resizer> = RefCell::new(Resizer::new());
}

/// # Safety
/// The caller supplies distinct, packed RGBA buffers, with the specified
/// dimensions and exclusive access to the output for the whole call.
#[no_mangle]
pub unsafe extern "C" fn scale_rgba(
    input: *const u8,
    output: *mut u8,
    w: u32,
    h: u32,
    tw: u32,
    th: u32,
    linear: u32,
) -> i32 {
    if input.is_null()
        || output.is_null()
        || [w, h, tw, th].iter().any(|d| !(1..=16_384).contains(d))
    {
        return 1;
    }
    let src = slice::from_raw_parts(input, (w * h * 4) as usize);
    let dst = slice::from_raw_parts_mut(output, (tw * th * 4) as usize);
    let Ok(a) = ImageRef::new(w, h, src, PixelType::U8x4) else {
        return 2;
    };
    let Ok(mut b) = Image::from_slice_u8(tw, th, dst, PixelType::U8x4) else {
        return 3;
    };
    let alg = if linear == 0 {
        ResizeAlg::Nearest
    } else {
        ResizeAlg::Interpolation(FilterType::Bilinear)
    };
    let config = ResizeOptions::new().resize_alg(alg).use_alpha(true);
    RESIZER.with(|cell| i32::from(cell.borrow_mut().resize(&a, &mut b, &config).is_err()))
}
