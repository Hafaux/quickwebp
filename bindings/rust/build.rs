//! Builds the static codec with the CMake project at the repository root.

use std::collections::hash_map::DefaultHasher;
use std::env;
use std::ffi::OsString;
use std::fs;
use std::hash::{Hash, Hasher};
use std::path::Path;

const SOURCES: &[&str] = &[
    "CMakeLists.txt",
    "cmake",
    "include/quickwebp/wll.h",
    "platform",
    "bindings/rust/build.rs",
    "src/sources.txt",
    "src/core",
    "src/vp8",
    "src/vp8l",
];

fn main() {
    for path in SOURCES {
        println!("cargo:rerun-if-changed={path}");
    }
    // Documentation needs no native code, and docs.rs has no network access.
    println!("cargo:rerun-if-env-changed=DOCS_RS");
    if env::var_os("DOCS_RS").is_some() {
        return;
    }

    let os = cargo_var("CARGO_CFG_TARGET_OS");
    let x64 = cargo_var("CARGO_CFG_TARGET_ARCH") == "x86_64";
    let msvc = cargo_var("CARGO_CFG_TARGET_ENV") == "msvc";
    let (lossless, lossy) = (feature("LOSSLESS"), feature("LOSSY"));
    let threads = feature("THREADS");
    assert!(lossless || lossy, "enable the lossless or lossy feature");

    let dispatch = x64 && feature("X86_DISPATCH");

    let mut config = cmake::Config::new(cargo_var("CARGO_MANIFEST_DIR"));
    // Keep the codec optimized in debug builds of the application.
    config.profile("Release");
    config.define("CMAKE_INSTALL_LIBDIR", "lib");
    for (name, on) in [
        ("BUILD_SHARED_LIBS", false),
        ("QUICKWEBP_BUILD_CLI", false),
        ("QUICKWEBP_BUILD_SPRITES", false),
        ("QUICKWEBP_BUILD_TESTS", false),
        ("QUICKWEBP_INSTALL", true),
        ("QUICKWEBP_LTO", false),
        ("QUICKWEBP_PYTHON_ACCELERATOR", false),
        ("QUICKWEBP_NO_DECODE", !feature("DECODE")),
        ("QUICKWEBP_NO_LOSSLESS", !lossless),
        ("QUICKWEBP_NO_LOSSY", !lossy),
        ("QUICKWEBP_NO_THREADS", !threads),
        ("QUICKWEBP_X86_DISPATCH", dispatch),
        ("QUICKWEBP_FETCH_SIMDE", x64 && feature("FETCH_SIMDE")),
    ] {
        config.define(name, if on { "ON" } else { "OFF" });
    }

    // CMake reads SIMDE_ROOT itself. The cmake crate reads the others.
    println!("cargo:rerun-if-env-changed=SIMDE_ROOT");
    println!("cargo:rerun-if-env-changed=MACOSX_DEPLOYMENT_TARGET");
    if os == "macos" && env::var_os("MACOSX_DEPLOYMENT_TARGET").is_none() {
        // The default would be the SDK version, which is newer than the
        // version that rustc links for.
        env::set_var("MACOSX_DEPLOYMENT_TARGET", "11.0");
    }
    // Keep dependency files, incremental objects and the optional SIMDe
    // checkout across source edits. A change of toolchain or flags must
    // also invalidate CMake's compiler probes.
    let mut flags = DefaultHasher::new();
    for name in [
        "SIMDE_ROOT",
        "MACOSX_DEPLOYMENT_TARGET",
        "CARGO_CFG_TARGET_FEATURE",
    ] {
        env::var_os(name).hash(&mut flags);
    }
    for name in ["CFLAGS", "CMAKE", "AR"] {
        target_var(name).hash(&mut flags);
    }
    let toolchain = target_var("CMAKE_TOOLCHAIN_FILE");
    toolchain.hash(&mut flags);
    if let Some(path) = toolchain.filter(|p| Path::new(p).is_file()) {
        println!("cargo:rerun-if-changed={}", Path::new(&path).display());
        fs::read(path)
            .expect("could not read CMake toolchain")
            .hash(&mut flags);
    }
    let compiler = target_var("CC");
    let generator = target_var("CMAKE_GENERATOR");
    (&compiler, &generator).hash(&mut flags);
    if msvc {
        use_clang_cl(&mut config, compiler, generator);
    }

    let out = cargo_var("OUT_DIR");
    let cache = Path::new(&out).join("build");
    let stamp = Path::new(&out).join("quickwebp-toolchain");
    let signature = flags.finish().to_string();
    if cache.exists() && fs::read_to_string(&stamp).ok().as_ref() != Some(&signature) {
        fs::remove_dir_all(&cache).expect("could not clear the CMake build folder");
    }
    let prefix = config.build();
    fs::write(stamp, signature).expect("could not record CMake toolchain");

    println!(
        "cargo:include={}",
        prefix.join("include/quickwebp").display()
    );
    println!(
        "cargo:rustc-link-search=native={}",
        prefix.join("lib").display()
    );
    println!("cargo:rustc-link-lib=static=quickwebp");
    if os == "linux" {
        println!("cargo:rustc-link-lib=m");
        if threads {
            println!("cargo:rustc-link-lib=pthread");
        }
    }
}

/// The sources use GNU attributes and vector types, which cl.exe lacks.
/// clang-cl has them and keeps the MSVC ABI.
fn use_clang_cl(
    config: &mut cmake::Config,
    compiler: Option<OsString>,
    generator: Option<OsString>,
) {
    let visual_studio = generator.map_or(true, |name| {
        name.to_string_lossy().starts_with("Visual Studio")
    });
    if visual_studio {
        config.generator_toolset("ClangCL");
        // The cmake crate replaces these flags for the default generator and
        // leaves out the optimization level.
        config.define("CMAKE_C_FLAGS_RELEASE", "/O2 /DNDEBUG");
    } else if compiler.is_none() {
        env::set_var("CC", "clang-cl");
    }
    let static_crt = env::var("CARGO_CFG_TARGET_FEATURE")
        .is_ok_and(|features| features.split(',').any(|name| name == "crt-static"));
    config.define(
        "CMAKE_MSVC_RUNTIME_LIBRARY",
        if static_crt {
            "MultiThreaded"
        } else {
            "MultiThreadedDLL"
        },
    );
}

fn feature(name: &str) -> bool {
    env::var_os(format!("CARGO_FEATURE_{name}")).is_some()
}

fn cargo_var(name: &str) -> String {
    env::var(name).unwrap_or_else(|error| panic!("{name}: {error}"))
}

/// Reads a variable with the same target-specific names as the cmake crate.
fn target_var(name: &str) -> Option<OsString> {
    let target = cargo_var("TARGET");
    let kind = if cargo_var("HOST") == target {
        "HOST"
    } else {
        "TARGET"
    };
    let names = [
        format!("{name}_{target}"),
        format!("{name}_{}", target.replace('-', "_")),
        format!("{kind}_{name}"),
        name.to_owned(),
    ];
    for name in &names {
        println!("cargo:rerun-if-env-changed={name}");
    }
    names.iter().find_map(env::var_os)
}
