//! Compares the public declarations and constants in `quickwebp.h` with the bindings.

use std::collections::BTreeSet;

use quickwebp_sys::*;

const HEADER: &str = concat!(
    include_str!("../../../include/webp/quickwebp.h"),
    include_str!("../../../include/quickwebp/quickwebp.h")
);
const BINDINGS: &str = include_str!("../lib.rs");

/// Collects each identifier that directly follows `before` and precedes `after`.
fn names<'a>(text: &'a str, before: &str, after: char) -> BTreeSet<&'a str> {
    text.match_indices(after)
        .filter_map(|(end, _)| {
            let head = &text[..end];
            let start = head
                .rfind(|c: char| !c.is_ascii_alphanumeric() && c != '_')
                .map_or(0, |i| i + 1);
            (head[start..].starts_with("qw_") && head[..start].ends_with(before))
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
    assert!(expected.contains("qw_encoder_encode_to"));
    assert_eq!(names(BINDINGS, "pub fn ", '('), expected);
    for name in expected {
        let start = format!("{name}(");
        let (before, tail) = header.split_once(&start).unwrap();
        let c_result = before.lines().last().unwrap().replace(' ', "");
        let c_args = tail
            .split_once(')')
            .unwrap()
            .0
            .split(',')
            .map(str::trim)
            .filter(|s| *s != "void")
            .map(|s| {
                s.trim_end_matches(|c: char| c.is_alphanumeric() || c == '_')
                    .split_whitespace()
                    .collect::<String>()
            })
            .collect::<Vec<_>>();
        let decl = BINDINGS.split_once(&format!("pub fn {start}")).unwrap().1;
        let (args, tail) = decl.split_once(')').unwrap();
        let result = tail.split_once(';').unwrap().0.trim();
        let rust_result = result.strip_prefix("->").map_or("void".to_owned(), c_type);
        let rust_args = args
            .split(',')
            .map(str::trim)
            .filter(|s| !s.is_empty())
            .map(|s| c_type(s.split_once(':').unwrap().1))
            .collect::<Vec<_>>();
        assert_eq!(c_args, rust_args, "parameters of {name}");
        assert_eq!(c_result, rust_result, "return type of {name}");
    }
}

// The ABI uses only integer types, named handles, a callback and pointers.
fn c_type(rust: &str) -> String {
    let parts: Vec<_> = rust.split_whitespace().collect();
    let (base, pointers) = parts.split_last().unwrap();
    let scalar = match *base {
        "c_int" => "int",
        "usize" => "size_t",
        "c_char" => "char",
        "c_void" => "void",
        "u8" => "uint8_t",
        ty => ty,
    };
    let prefix = if pointers.contains(&"*const") {
        "const"
    } else {
        ""
    };
    format!("{prefix}{scalar}{}", "*".repeat(pointers.len()))
}

#[test]
fn constants_match() {
    let header = header_without_comments();
    let version = format!("#define QUICKWEBP_VERSION \"{QUICKWEBP_VERSION}\"\n");
    assert!(header.contains(&version));
    assert_eq!(env!("CARGO_PKG_VERSION"), QUICKWEBP_VERSION);

    for (name, value) in [
        ("QW_MAX_WORKERS", QW_MAX_WORKERS),
        ("QW_MAX_DIMENSION", QW_MAX_DIMENSION),
        ("QW_LOSSY_MAX_DIMENSION", QW_LOSSY_MAX_DIMENSION),
    ] {
        assert!(
            header.contains(&format!("#define {name} {value}\n")),
            "{name}"
        );
    }
    for (name, mebibytes) in [
        (
            "QW_DEFAULT_MAX_INPUT_BYTES",
            QW_DEFAULT_MAX_INPUT_BYTES >> 20,
        ),
        (
            "QW_DEFAULT_MAX_WORKSPACE_BYTES",
            QW_DEFAULT_MAX_WORKSPACE_BYTES >> 20,
        ),
        ("QW_DEFAULT_CACHE_LIMIT", QW_DEFAULT_CACHE_LIMIT >> 20),
    ] {
        let line = format!("#define {name} ((size_t){mebibytes} * 1024 * 1024)\n");
        assert!(header.contains(&line), "{name}");
    }
    let pixels = format!("#define QW_DEFAULT_MAX_PIXELS ((size_t){QW_DEFAULT_MAX_PIXELS})\n");
    assert!(header.contains(&pixels));

    let statuses = [
        ("QW_OK", QW_OK),
        ("QW_ERR_INVALID_ARG", QW_ERR_INVALID_ARG),
        ("QW_ERR_OUT_OF_MEMORY", QW_ERR_OUT_OF_MEMORY),
        ("QW_ERR_INVALID_DATA", QW_ERR_INVALID_DATA),
        ("QW_ERR_UNSUPPORTED", QW_ERR_UNSUPPORTED),
        ("QW_ERR_LIMIT", QW_ERR_LIMIT),
        ("QW_ERR_DIMENSIONS", QW_ERR_DIMENSIONS),
        ("QW_ERR_PARTITION", QW_ERR_PARTITION),
        ("QW_ERR_OUTPUT", QW_ERR_OUTPUT),
    ];
    assert_eq!(enums(&header), [statuses.to_vec()]);
    let opts = qw_encode_options::default();
    let init = format!(
        "#define QW_ENCODE_OPTIONS_INIT {{ {}, {}, {} }}",
        opts.lossless, opts.quality, opts.effort
    );
    assert!(header.contains(&init));
    #[cfg(feature = "alloc")]
    assert_eq!(opts, EncodeOptions::default().into());
}

#[test]
fn encode_contract_matches() {
    let c = header_without_comments()
        .split_whitespace()
        .collect::<Vec<_>>()
        .join(" ");
    assert!(
        c.contains("typedef struct qw_encode_options { int lossless; int quality; int effort; } qw_encode_options;")
    );
    assert_eq!(
        std::mem::size_of::<qw_encode_options>(),
        3 * std::mem::size_of::<std::ffi::c_int>()
    );
    assert_eq!(std::mem::offset_of!(qw_encode_options, lossless), 0);
    assert_eq!(
        std::mem::offset_of!(qw_encode_options, quality),
        std::mem::size_of::<std::ffi::c_int>()
    );
    assert_eq!(
        std::mem::offset_of!(qw_encode_options, effort),
        2 * std::mem::size_of::<std::ffi::c_int>()
    );
}

/// Evaluates the members of each enum as C does.
fn enums(header: &str) -> Vec<Vec<(&str, i32)>> {
    header
        .split("enum qw_status {")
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
