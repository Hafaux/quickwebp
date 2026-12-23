//! Encodes a file of raw RGBA pixels directly into a `Vec<u8>`.
//!
//! ```sh
//! magick input.png -depth 8 input.rgba
//! cargo run --release --example encode -- input.rgba 640 480 output.webp 80
//! ```
//!
//! Leave out the quality for lossless output.

use std::error::Error;
use std::process::ExitCode;

use quickwebp_sys::{Encoder, Format};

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
    let (input, width, height, output, format) = match args.as_slice() {
        [input, width, height, output] => (input, width, height, output, Format::Lossless),
        [input, width, height, output, quality] => {
            let quality = quality.parse()?;
            (input, width, height, output, Format::Lossy { quality })
        }
        _ => return Err("usage: encode INPUT.rgba WIDTH HEIGHT OUTPUT.webp [QUALITY]".into()),
    };
    let rgba = std::fs::read(input)?;
    let mut webp = Vec::new();
    let size =
        Encoder::new()?.encode_into(&rgba, width.parse()?, height.parse()?, format, &mut webp)?;
    std::fs::write(output, &webp)?;
    println!("Wrote {size} bytes to {output}");
    Ok(())
}
