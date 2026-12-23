use std::ffi::c_void;
use std::ptr;

use quickwebp_sys::*;

unsafe extern "C" fn reserve(context: *mut c_void, bytes: usize) -> *mut u8 {
    let out = unsafe { &mut *context.cast::<Vec<u8>>() };
    out.reserve_exact(bytes);
    out.spare_capacity_mut().as_mut_ptr().cast()
}

#[test]
fn reports_disabled_codecs() {
    for (mode, enabled) in [
        (WLL_MODE_LOSSLESS, cfg!(feature = "lossless")),
        (WLL_MODE_LOSSY, cfg!(feature = "lossy")),
        (WLL_MODE_LOSSY_COMPACT, cfg!(feature = "lossy")),
    ] {
        let pixel = [10, 20, 30, 40];
        let mut out = Vec::<u8>::new();
        let mut written = usize::MAX;
        let status = unsafe {
            let encoder = wll_encoder_new();
            assert!(!encoder.is_null());
            let status = wll_encoder_encode_to(
                encoder,
                pixel.as_ptr(),
                1,
                1,
                pixel.len(),
                mode,
                0,
                Some(reserve),
                ptr::from_mut(&mut out).cast(),
                &mut written,
            );
            wll_encoder_free(encoder);
            status
        };
        assert_eq!(
            status,
            if enabled { WLL_OK } else { WLL_ERR_UNSUPPORTED },
            "mode {mode}"
        );
        assert_eq!(written > 0, enabled, "mode {mode}");
    }
}
