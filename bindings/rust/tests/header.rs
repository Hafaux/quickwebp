//! Compares the names and constants in `wll.h` with the bindings.

use std::collections::BTreeSet;

use quickwebp_sys::*;

const HEADER: &str = include_str!("../../../include/quickwebp/wll.h");
const BINDINGS: &str = include_str!("../lib.rs");

/// Collects each identifier that directly follows `before` and precedes `after`.
fn names<'a>(text: &'a str, before: &str, after: char) -> BTreeSet<&'a str> {
    text.match_indices(after)
        .filter_map(|(end, _)| {
            let head = &text[..end];
            let start = head
                .rfind(|c: char| !c.is_ascii_alphanumeric() && c != '_')
                .map_or(0, |i| i + 1);
            (head[start..].starts_with("wll_") && head[..start].ends_with(before))
                .then_some(&head[start..])
        })
        .collect()
}

fn header_without_comments() -> String {
    let mut text = String::new();
    let mut rest = HEADER;
    while let Some((code, comment)) = rest.split_once("/*") {
        text.push_str(code);
        rest = comment.split_once("*/").expect("unterminated comment").1;
    }
    text + rest
}

#[test]
fn declares_every_function() {
    let header = header_without_comments();
    let expected = names(&header, "", '(');
    assert!(expected.contains("wll_encoder_encode_to"));
    assert_eq!(names(BINDINGS, "pub fn ", '('), expected);
}

#[test]
fn constants_match() {
    let header = header_without_comments();
    let version = format!("#define QUICKWEBP_VERSION \"{QUICKWEBP_VERSION}\"\n");
    assert!(header.contains(&version));
    assert_eq!(env!("CARGO_PKG_VERSION"), QUICKWEBP_VERSION);

    for (name, value) in [
        ("WLL_MAX_WORKERS", WLL_MAX_WORKERS),
        ("WLL_MAX_DIMENSION", WLL_MAX_DIMENSION),
        ("WLL_LOSSY_MAX_DIMENSION", WLL_LOSSY_MAX_DIMENSION),
    ] {
        assert!(
            header.contains(&format!("#define {name} {value}\n")),
            "{name}"
        );
    }
    for (name, mebibytes) in [
        (
            "WLL_DEFAULT_MAX_INPUT_BYTES",
            WLL_DEFAULT_MAX_INPUT_BYTES >> 20,
        ),
        (
            "WLL_DEFAULT_MAX_WORKSPACE_BYTES",
            WLL_DEFAULT_MAX_WORKSPACE_BYTES >> 20,
        ),
        ("WLL_DEFAULT_CACHE_LIMIT", WLL_DEFAULT_CACHE_LIMIT >> 20),
    ] {
        let line = format!("#define {name} ((size_t){mebibytes} << 20)\n");
        assert!(header.contains(&line), "{name}");
    }
    let pixels = format!("#define WLL_DEFAULT_MAX_PIXELS ((size_t){WLL_DEFAULT_MAX_PIXELS})\n");
    assert!(header.contains(&pixels));

    let statuses = [
        ("WLL_OK", WLL_OK),
        ("WLL_ERR_INVALID_ARG", WLL_ERR_INVALID_ARG),
        ("WLL_ERR_OUT_OF_MEMORY", WLL_ERR_OUT_OF_MEMORY),
        ("WLL_ERR_INVALID_DATA", WLL_ERR_INVALID_DATA),
        ("WLL_ERR_UNSUPPORTED", WLL_ERR_UNSUPPORTED),
        ("WLL_ERR_LIMIT", WLL_ERR_LIMIT),
        ("WLL_ERR_DIMENSIONS", WLL_ERR_DIMENSIONS),
        ("WLL_ERR_PARTITION", WLL_ERR_PARTITION),
        ("WLL_ERR_OUTPUT", WLL_ERR_OUTPUT),
    ];
    let levels = [
        ("WLL_LEVEL_FAST", WLL_LEVEL_FAST),
        ("WLL_LEVEL_HIGH", WLL_LEVEL_HIGH),
        ("WLL_LEVEL_DEFAULT", WLL_LEVEL_DEFAULT),
        ("WLL_LEVEL_COMPACT", WLL_LEVEL_COMPACT),
    ];
    let modes = [
        ("WLL_MODE_LOSSLESS", WLL_MODE_LOSSLESS),
        ("WLL_MODE_LOSSY", WLL_MODE_LOSSY),
        ("WLL_MODE_LOSSY_COMPACT", WLL_MODE_LOSSY_COMPACT),
    ];
    let expected = [&statuses[..], &levels, &modes].map(<[_]>::to_vec);
    assert_eq!(enums(&header), expected);
}

/// Evaluates the members of each enum as C does.
fn enums(header: &str) -> Vec<Vec<(&str, i32)>> {
    header
        .split("enum {")
        .skip(1)
        .map(|text| {
            let (body, _) = text.split_once('}').expect("unterminated enum");
            let mut members: Vec<(&str, i32)> = Vec::new();
            for item in body
                .split(',')
                .map(str::trim)
                .filter(|item| !item.is_empty())
            {
                let next = members.last().map_or(0, |member| member.1 + 1);
                let (name, value) = match item.split_once('=') {
                    None => (item, next),
                    Some((name, value)) => {
                        let known =
                            |other: &str| members.iter().find(|m| m.0 == other).map(|m| m.1);
                        let value = value.trim();
                        let number = value.parse().ok().or_else(|| known(value));
                        (name.trim(), number.expect("unknown enum value"))
                    }
                };
                members.push((name, value));
            }
            members
        })
        .collect()
}
