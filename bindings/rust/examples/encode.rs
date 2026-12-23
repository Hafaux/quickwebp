//! Encodes a file of raw RGBA pixels directly into a `Vec<u8>`.
//!
//! ```sh
//! magick input.png -depth 8 input.rgba
//! cargo run --release --example encode -- input.rgba 640 480 output.webp 80
//! ```
//!
//! Pass --lossless in place of the quality for exact RGBA.

use std::error::Error;
use std::process::ExitCode;

use quickwebp_sys::{EncodeOptions, Encoder};

fn main() -> ExitCode {
    match run() {
        Ok(()) => ExitCode::SUCCESS,
        Err(error) => {
            eprintln!("{error}");
            ExitCode::FAILURE
        }
    }
}

fn run() -> Result<(), Box<dyn Error>> {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let [input, width, height, output, rest @ ..] = args.as_slice() else {
        return Err(
            "usage: encode INPUT.rgba WIDTH HEIGHT OUTPUT.webp [QUALITY | --lossless]".into(),
        );
    };
    let mut options = EncodeOptions::default();
    match rest {
        [] => (),
        [value] if value == "--lossless" => options.lossless = true,
        [value] => options.quality = value.parse()?,
        _ => return Err("expected a quality or --lossless".into()),
    }
    let rgba = std::fs::read(input)?;
    let mut webp = Vec::new();
    let size =
        Encoder::new()?.encode_into(&rgba, width.parse()?, height.parse()?, options, &mut webp)?;
    std::fs::write(output, &webp)?;
    println!("Wrote {size} bytes to {output}");
    Ok(())
}
