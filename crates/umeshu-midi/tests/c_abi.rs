//! Exercise the actual shared library from a strict C11 client on the host.
#![cfg(any(target_os = "macos", target_os = "linux"))]

#[test]
fn c11_synthesizer() {
    let status = std::process::Command::new("python3")
        .current_dir(env!("CARGO_MANIFEST_DIR"))
        .args(["-I", "tests/c_abi.py", env!("CARGO")])
        .arg(if cfg!(debug_assertions) {
            "dev"
        } else {
            "release"
        })
        .status()
        .expect("run MIDI ABI harness");
    assert!(status.success());
}
