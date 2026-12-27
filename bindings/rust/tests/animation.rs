use quickwebp_sys::*;
#[test]
fn animation() {
    let mut enc = AnimationEncoder::new(4, 3, 7, 0xdeadbeef).unwrap();
    let mut pixels = [97; 48];
    pixels[3] = 0;
    let exact = EncodeOptions {
        lossless: true,
        ..Default::default()
    };
    enc.set_chunk(b"EXIF", b"123").unwrap();
    enc.add(&pixels, 12, exact).unwrap();
    let mut changed = pixels;
    changed[44] = 11;
    enc.add(&changed, 30, exact).unwrap();
    enc.add(&changed, 4, exact).unwrap();
    assert!(enc.add(&[], 10, exact).is_err());
    let file = enc.assemble().unwrap();
    let mut player = Animation::new(&file).unwrap();
    assert_eq!(player.info().frame_count, 3);
    assert_eq!(player.chunk(b"EXIF"), Some(&b"123"[..]));
    assert_eq!(player.frame(1).unwrap().width, 2);
    assert!(player.frame(3).is_none());
    for _ in 0..2 {
        for (expected, ms) in [(&pixels, 12), (&changed, 42), (&changed, 46)] {
            assert_eq!(player.next_frame().unwrap(), Some((&expected[..], ms)));
        }
        assert!(player.next_frame().unwrap().is_none());
        player.reset();
    }
    let frame = player.frame(1).unwrap();
    let image = player.extract(1).unwrap();
    enc.push(&image, frame.placement).unwrap();
    enc.add(&pixels, 31, Default::default()).unwrap();
    let encoded = enc.assemble().unwrap();
    assert!(!Animation::new(&encoded).unwrap().frame(4).unwrap().lossless);
    assert!(Animation::with_limits(
        &file,
        qw_anim_limits {
            frames: 2,
            ..Default::default()
        }
    )
    .is_err());
}
