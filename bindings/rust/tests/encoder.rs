// SPDX-License-Identifier: Apache-2.0
use quickwebp_sys::*;

#[test]
fn append_maps_every_alpha_and_restores_exact() {
    let source: Vec<u8> = (0u8..=255).flat_map(|a| [a, 71, 255 - a, a]).collect();
    let mut mapped = source.clone();
    let table = std::array::from_fn(|a| ((a / 31) * 31) as u8);
    for px in mapped.chunks_exact_mut(4) {
        px[3] = table[px[3] as usize];
    }
    let mut encoder = Encoder::new().unwrap();
    encoder.set_cache_limit(32 << 20).unwrap();
    encoder.set_threads(1).unwrap();
    for quality in [80, 90, 100] {
        let options = EncodeOptions {
            quality,
            effort: 1,
            ..Default::default()
        };
        let mut both = vec![31, 42];
        encoder.set_alpha_lut(Some(&table)).unwrap();
        let n = encoder
            .encode_into(&source, 16, 16, options, &mut both)
            .unwrap();
        encoder.set_alpha_lut(None).unwrap();
        let m = encoder
            .encode_into(&mapped, 16, 16, options, &mut both)
            .unwrap();
        assert_eq!(n, m);
        assert_eq!(&both[..2], &[31, 42]);
        assert_eq!(&both[2..2 + n], &both[2 + n..]);
        let mut exact = vec![];
        encoder
            .encode_into(&source, 16, 16, options, &mut exact)
            .unwrap();
        assert_ne!(&both[2..2 + n], exact.as_slice());
    }
}

#[test]
fn invalid_input_preserves_output() {
    let mut encoder = Encoder::new().unwrap();
    let mut out = vec![0x34, 0xab];
    let options = EncodeOptions::default();
    for (w, h) in [(0, 0), (1, 2), (u32::MAX, u32::MAX)] {
        assert!(encoder
            .encode_into(&[0; 4], w, h, options, &mut out)
            .is_err());
    }
    let err = encoder
        .encode_into(
            &[0; 4],
            1,
            1,
            EncodeOptions {
                quality: 101,
                ..Default::default()
            },
            &mut out,
        )
        .unwrap_err();
    assert_eq!(err.0, QW_ERR_INVALID_ARG);
    assert!(!err.to_string().is_empty());
    assert_eq!(out, [0x34, 0xab]);
}

#[test]
fn one_shot_encode() {
    let rgba = [16, 77, 42, 0, 98, 74, 30, 255];
    let opts = EncodeOptions::default();
    assert_eq!(opts.effort, 1);
    let mut expected = Vec::new();
    Encoder::new()
        .unwrap()
        .encode_into(&rgba, 2, 1, opts, &mut expected)
        .unwrap();
    assert_eq!(encode(&rgba, 2, 1, opts).unwrap(), expected);
    assert!(encode(&rgba, 2, 2, opts).is_err());
}
