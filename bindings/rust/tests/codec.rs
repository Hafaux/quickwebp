use std::ffi::{c_int, c_void, CStr};
use std::ptr;
use std::thread::{self, ThreadId};

use quickwebp_sys::*;

const WIDTH: usize = 97;
const HEIGHT: usize = 61;
const STRIDE: usize = WIDTH * 4;
const fn settings(lossless: c_int, quality: c_int, effort: c_int) -> qw_encode_options {
    qw_encode_options {
        lossless,
        quality,
        effort,
    }
}

const SETTINGS: [qw_encode_options; 5] = [
    settings(1, 75, 0),
    settings(1, 75, 1),
    settings(1, 75, 2),
    settings(0, 80, 0),
    settings(0, 100, 1),
];

struct Encoder(*mut qw_encoder);

impl Encoder {
    fn new() -> Self {
        let encoder = unsafe { qw_encoder_new() };
        assert!(!encoder.is_null());
        Self(encoder)
    }

    fn encode_to(
        &self,
        rgba: &[u8],
        options: qw_encode_options,
        out: &mut Output,
    ) -> (qw_status, usize) {
        assert_eq!(rgba.len(), STRIDE * HEIGHT);
        let mut written = usize::MAX;
        let status = unsafe {
            qw_encoder_encode_to(
                self.0,
                rgba.as_ptr(),
                WIDTH as c_int,
                HEIGHT as c_int,
                STRIDE,
                &options,
                Some(reserve),
                ptr::from_mut(out).cast(),
                &mut written,
            )
        };
        (status, written)
    }

    fn encode(&self, rgba: &[u8], options: qw_encode_options) -> Vec<u8> {
        let mut out = Output::default();
        let (status, written) = self.encode_to(rgba, options, &mut out);
        assert_eq!(status, QW_OK);
        unsafe { out.file.set_len(written) };
        out.file
    }
}

impl Drop for Encoder {
    fn drop(&mut self) {
        unsafe { qw_encoder_free(self.0) }
    }
}

/// The vector and a record of each reserve call.
#[derive(Default)]
struct Output {
    file: Vec<u8>,
    refuse: bool,
    calls: Vec<(ThreadId, usize, *mut u8)>,
}

unsafe extern "C" fn reserve(context: *mut c_void, bytes: usize) -> *mut u8 {
    let out = unsafe { &mut *context.cast::<Output>() };
    let storage = if out.refuse {
        ptr::null_mut()
    } else {
        out.file.reserve_exact(bytes);
        out.file.spare_capacity_mut().as_mut_ptr().cast()
    };
    out.calls.push((thread::current().id(), bytes, storage));
    storage
}

/// Smooth color with every alpha value, including color under zero alpha.
fn picture() -> Vec<u8> {
    (0..WIDTH * HEIGHT)
        .flat_map(|i| {
            let (x, y) = (i % WIDTH, i / WIDTH);
            [(x * 2) as u8, (y * 4) as u8, (x + y) as u8, (i * 7) as u8]
        })
        .collect()
}

fn decode(file: &[u8]) -> Vec<u8> {
    let (mut pixels, mut width, mut height) = (ptr::null_mut(), 0, 0);
    let status = unsafe {
        qw_decode_rgba(
            file.as_ptr(),
            file.len(),
            &mut pixels,
            &mut width,
            &mut height,
        )
    };
    assert_eq!(status, QW_OK);
    assert_eq!((width as usize, height as usize), (WIDTH, HEIGHT));
    let copy = unsafe { std::slice::from_raw_parts(pixels, STRIDE * HEIGHT) }.to_vec();
    unsafe { qw_free(pixels.cast()) };
    copy
}

fn alpha(rgba: &[u8]) -> Vec<u8> {
    rgba.iter().skip(3).step_by(4).copied().collect()
}

#[test]
fn writes_directly_into_a_vec() {
    let rgba = picture();
    let encoder = Encoder::new();
    for options in SETTINGS {
        let mut out = Output {
            file: b"prefix".to_vec(),
            ..Output::default()
        };
        let (status, written) = encoder.encode_to(&rgba, options, &mut out);
        assert_eq!(status, QW_OK);

        let [(caller, bytes, storage)] = out.calls[..] else {
            panic!("expected one reserve call, got {}", out.calls.len());
        };
        assert_eq!(caller, thread::current().id());
        assert_eq!(bytes, written);
        unsafe { out.file.set_len(out.file.len() + written) };
        assert_eq!(&out.file[..6], b"prefix");
        assert_eq!(out.file[6..].as_ptr(), storage.cast_const());

        let pixels = decode(&out.file[6..]);
        if options.lossless != 0 {
            assert_eq!(pixels, rgba);
        } else {
            assert_eq!(alpha(&pixels), alpha(&rgba));
        }
    }
}

#[test]
fn matches_the_allocating_calls() {
    const W: c_int = WIDTH as c_int;
    const H: c_int = HEIGHT as c_int;
    let rgba = picture();
    let encoder = Encoder::new();
    for options in SETTINGS {
        let expected = encoder.encode(&rgba, options);
        for reusable in [false, true] {
            let (mut file, mut size) = (ptr::null_mut(), 0);
            let status = unsafe {
                if reusable {
                    qw_encoder_encode(
                        encoder.0,
                        rgba.as_ptr(),
                        W,
                        H,
                        STRIDE,
                        &options,
                        &mut file,
                        &mut size,
                    )
                } else {
                    qw_encode_rgba(rgba.as_ptr(), W, H, STRIDE, &options, &mut file, &mut size)
                }
            };
            assert_eq!(status, QW_OK);
            assert_eq!(unsafe { std::slice::from_raw_parts(file, size) }, expected);
            unsafe { qw_free(file.cast()) };
        }
    }
}

#[test]
fn a_refused_buffer_leaves_the_encoder_usable() {
    let rgba = picture();
    let encoder = Encoder::new();
    for options in SETTINGS {
        let mut out = Output {
            refuse: true,
            ..Output::default()
        };
        let result = encoder.encode_to(&rgba, options, &mut out);
        assert_eq!(result, (QW_ERR_OUTPUT, 0));
        assert_eq!(out.calls.len(), 1);
        assert_eq!(
            alpha(&decode(&encoder.encode(&rgba, options))),
            alpha(&rgba)
        );
    }
}

#[test]
fn rejects_bad_arguments_before_reserving() {
    let rgba = picture();
    let encoder = Encoder::new();
    let mut out = Output::default();
    for options in [
        settings(1, 75, 3),
        settings(0, 101, 0),
        settings(3, 0, 0),
        settings(0, 75, 2),
    ] {
        let result = encoder.encode_to(&rgba, options, &mut out);
        assert_eq!(result, (QW_ERR_INVALID_ARG, 0));
    }
    // One row of a size that VP8L accepts and VP8 does not.
    let row = vec![0; QW_MAX_DIMENSION as usize * 4];
    let mut written = usize::MAX;
    let status = unsafe {
        qw_encoder_encode_to(
            encoder.0,
            row.as_ptr(),
            QW_MAX_DIMENSION,
            1,
            row.len(),
            ptr::null(),
            Some(reserve),
            ptr::from_mut(&mut out).cast(),
            &mut written,
        )
    };
    assert_eq!((status, written), (QW_ERR_DIMENSIONS, 0));
    assert!(out.calls.is_empty());
}

#[test]
fn maps_lossy_alpha() {
    let rgba = picture();
    let encoder = Encoder::new();
    let encode = || alpha(&decode(&encoder.encode(&rgba, settings(0, 80, 0))));

    assert_eq!(unsafe { qw_encoder_set_alpha_levels(encoder.0, 2) }, QW_OK);
    assert!(encode().iter().all(|&a| a == 0 || a == 255));

    let table: [u8; 256] = std::array::from_fn(|i| 255 - i as u8);
    assert_eq!(
        unsafe { qw_encoder_set_alpha_lut(encoder.0, table.as_ptr()) },
        QW_OK
    );
    let inverted: Vec<u8> = alpha(&rgba).iter().map(|a| 255 - a).collect();
    assert_eq!(encode(), inverted);

    assert_eq!(
        unsafe { qw_encoder_set_alpha_lut(encoder.0, ptr::null()) },
        QW_OK
    );
    assert_eq!(encode(), alpha(&rgba));
}

#[test]
fn decodes_into_rows_with_padding() {
    const PADDED: usize = STRIDE + 12;
    let rgba = picture();
    let file = Encoder::new().encode(&rgba, settings(1, 75, 0));
    let (data, size) = (file.as_ptr(), file.len());
    let (mut width, mut height) = (0, 0);
    let mut pixels = vec![0xa5; PADDED * HEIGHT];
    unsafe {
        assert_eq!(qw_get_info(data, size, &mut width, &mut height), QW_OK);
        assert_eq!((width as usize, height as usize), (WIDTH, HEIGHT));

        let decoder = qw_decoder_new();
        assert!(!decoder.is_null());
        let out = pixels.as_mut_ptr();
        assert_eq!(
            qw_decoder_set_limits(decoder, 1, usize::MAX, usize::MAX),
            QW_OK
        );
        assert_eq!(
            qw_decoder_decode(decoder, data, size, out, width, height, PADDED),
            QW_ERR_LIMIT
        );
        assert_eq!(
            qw_decoder_set_limits(decoder, WIDTH * HEIGHT, size, usize::MAX),
            QW_OK
        );
        assert_eq!(
            qw_decoder_decode(decoder, data, size, out, width, height, PADDED),
            QW_OK
        );
        qw_decoder_free(decoder);
    }
    for (actual, expected) in pixels.chunks(PADDED).zip(rgba.chunks(STRIDE)) {
        assert_eq!(&actual[..STRIDE], expected);
        assert_eq!(actual[STRIDE..], [0xa5; PADDED - STRIDE]);
    }
}

#[test]
fn describes_every_status() {
    let mut texts: Vec<_> = (QW_OK..=QW_ERR_OUTPUT)
        .map(|status| unsafe { CStr::from_ptr(qw_status_str(status)) })
        .collect();
    texts.sort_unstable();
    texts.dedup();
    assert_eq!(texts.len(), 9);
}
