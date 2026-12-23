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
    for (lossless, effort, enabled) in [
        (1, 0, cfg!(feature = "lossless")),
        (1, 1, cfg!(feature = "lossless")),
        (1, 2, cfg!(feature = "lossless")),
        (0, 0, cfg!(feature = "lossy")),
        (0, 1, cfg!(feature = "lossy")),
    ] {
        let options = qw_encode_options {
            lossless,
            effort,
            ..Default::default()
        };
        let pixel = [10, 20, 30, 40];
        let mut out = Vec::<u8>::new();
        let mut written = usize::MAX;
        let status = unsafe {
            let encoder = qw_encoder_new();
            assert!(!encoder.is_null());
            let status = qw_encoder_encode_to(
                encoder,
                pixel.as_ptr(),
                1,
                1,
                pixel.len(),
                &options,
                Some(reserve),
                ptr::from_mut(&mut out).cast(),
                &mut written,
            );
            qw_encoder_free(encoder);
            status
        };
        assert_eq!(
            status,
            if enabled { QW_OK } else { QW_ERR_UNSUPPORTED },
            "{options:?}"
        );
        assert_eq!(written > 0, enabled, "{options:?}");
    }
}
