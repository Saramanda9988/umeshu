//! Compile the public C layout checks alongside the Rust layout tests.
#![cfg(any(target_os = "linux", target_os = "macos"))]

#[test]
fn timer_header() {
    let result = std::process::Command::new("cc")
        .args([
            "-std=c11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-fsyntax-only",
            "-Iinclude",
            "tests/timer_abi.c",
        ])
        .status()
        .expect("host C compiler");
    assert!(result.success());
}
