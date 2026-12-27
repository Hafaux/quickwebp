// SPDX-License-Identifier: Apache-2.0
use quickwebp_sys::*;

const W: u32 = 131;
const H: u32 = 129;
const ROW: usize = W as usize * 4;
const N: usize = W as usize * H as usize;

fn sample() -> (Vec<u8>, Vec<u8>) {
    let source: Vec<u8> = (0..N)
        .flat_map(|i| [3, i as u8, 41, (i / 9) as u8])
        .collect();
    let mut enc = Encoder::new().unwrap();
    let mut bytes = vec![];
    let format = if cfg!(feature = "lossy") {
        EncodeOptions {
            quality: 80,
            effort: 1,
            ..Default::default()
        }
    } else {
        EncodeOptions {
            lossless: true,
            ..Default::default()
        }
    };
    enc.encode_into(&source, W, H, format, &mut bytes).unwrap();
    (source, bytes)
}

#[test]
fn decode_appends_and_respects_the_last_unpadded_row() {
    let (source, webp) = sample();
    let mut dec = Decoder::new().unwrap();
    dec.set_cache_limit(0).unwrap();
    assert_eq!(dec.dimensions(&webp).unwrap(), (W, H));

    let mut packed = Vec::with_capacity(2 + N * 4);
    packed.extend([17, 18]);
    let start = packed.as_ptr();
    assert_eq!(dec.decode_into(&webp, &mut packed).unwrap(), (W, H));
    assert_eq!(packed.as_ptr(), start);
    assert_eq!(packed.len(), 2 + N * 4);
    assert_eq!(&packed[..2], &[17, 18]);
    let expected = &packed[2..];
    if cfg!(feature = "lossy") {
        assert!(source
            .iter()
            .skip(3)
            .step_by(4)
            .eq(expected.iter().skip(3).step_by(4)));
    } else {
        assert_eq!(expected, source);
    }

    let stride = ROW + 5;
    let end = 7 + (H as usize - 1) * stride + ROW;
    let mut output = vec![0x39; end + 4];
    dec.set_threads(1).unwrap();
    dec.decode_strided(&webp, W, H, stride, &mut output[7..end])
        .unwrap();
    let mut reference = vec![0x39; end + 4];
    for (y, line) in expected.chunks_exact(ROW).enumerate() {
        let start = 7 + y * stride;
        reference[start..start + ROW].copy_from_slice(line);
    }
    assert_eq!(output, reference);
    for pitch in [0, ROW - 1, stride, usize::MAX] {
        assert_eq!(
            dec.decode_strided(&webp, W, H, pitch, &mut output[7..end - 1]),
            Err(WebpError(QW_ERR_INVALID_ARG))
        );
    }
    assert!(dec
        .decode_strided(&webp, W, 0, stride, &mut output)
        .is_err());
    assert!(dec
        .decode_strided(&webp, W, H - 1, stride, &mut output)
        .is_err());
    assert_eq!(output, reference);
}

#[test]
fn limits_precede_reservation_and_errors_leave_output_intact() {
    let (_, webp) = sample();
    let mut dec = Decoder::new().unwrap();
    let mut out = vec![22];
    let capacity = out.capacity();
    for (pixels, bytes) in [(N - 1, webp.len()), (N, webp.len() - 1)] {
        dec.set_limits(pixels, bytes, usize::MAX).unwrap();
        assert_eq!(
            dec.set_limits(0, usize::MAX, usize::MAX),
            Err(WebpError(QW_ERR_INVALID_ARG))
        );
        assert_eq!(
            dec.decode_into(&webp, &mut out),
            Err(WebpError(QW_ERR_LIMIT))
        );
        assert_eq!(out.capacity(), capacity);
    }
    dec.set_limits(N, webp.len(), 1).unwrap();
    assert_eq!(
        dec.decode_into(&webp, &mut out),
        Err(WebpError(QW_ERR_LIMIT))
    );
    assert_eq!(out, [22]);
    dec.set_limits(N, webp.len(), QW_DEFAULT_MAX_WORKSPACE_BYTES)
        .unwrap();
    assert!(dec.decode_into(&webp[..20], &mut out).is_err());
    assert_eq!(out, [22]);
    let mut dec = std::thread::spawn(move || dec).join().unwrap();
    assert_eq!(dec.decode_into(&webp, &mut out).unwrap(), (W, H));
    assert_eq!(out.len(), 1 + N * 4);
}

#[test]
fn a_damaged_file_does_not_reserve_its_claimed_size() {
    let mut file = b"RIFF\x14\0\0\0WEBPVP8L\x08\0\0\0\x2f".to_vec();
    file.extend((4999u32 | 4999 << 14).to_le_bytes());
    file.extend([0xff; 3]);
    let mut dec = Decoder::new().unwrap();
    assert_eq!(dec.dimensions(&file).unwrap(), (5000, 5000));
    let mut rgba = Vec::new();
    assert!(dec.decode_into(&file, &mut rgba).is_err());
    assert_eq!(rgba.capacity(), 0);
}

#[test]
fn one_shot_decode() {
    let (_, bytes) = sample();
    let mut expected = Vec::new();
    Decoder::new()
        .unwrap()
        .decode_into(&bytes, &mut expected)
        .unwrap();
    assert_eq!(decode(&bytes).unwrap(), (W, H, expected));
    assert!(decode(b"bad").is_err());
}
