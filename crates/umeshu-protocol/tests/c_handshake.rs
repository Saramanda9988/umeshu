//! Read a handshake produced by a C client using the shipped header.
#![cfg(any(target_os = "linux", target_os = "macos"))]

use std::{path::Path, process::Command};
use umeshu_protocol::{ClientRole, HandshakePayload, MessageKind, decode_header, decode_payload};

#[test]
fn host_decodes_c_client_handshake() {
    let root = Path::new(env!("CARGO_MANIFEST_DIR"));
    let temp = Command::new("mktemp")
        .args(["-d"])
        .output()
        .expect("create scratch directory");
    assert!(temp.status.success());
    let dir = Path::new(std::str::from_utf8(&temp.stdout).unwrap().trim());
    let exe = dir.join("handshake");
    let compiler = Command::new("cc")
        .args(["-std=c11", "-Wall", "-Werror", "-I"])
        .arg(root.join("include"))
        .arg(root.join("tests/handshake.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .expect("run host C compiler");
    assert!(
        compiler.status.success(),
        "{}",
        String::from_utf8_lossy(&compiler.stderr)
    );
    let sample = Command::new(exe).output().expect("run C client");
    std::fs::remove_dir_all(dir).unwrap();
    assert!(sample.status.success());
    let (header, kind) = decode_header(&sample.stdout).unwrap();
    assert_eq!(kind, MessageKind::Handshake);
    assert_eq!(header.attached_fds, 0);
    assert_eq!(sample.stdout.len(), 16 + 8);
    let hello = decode_payload::<HandshakePayload>(&sample.stdout).unwrap();
    assert_eq!(hello.pid, 0x12345678);
    assert_eq!(hello.client_role, ClientRole::WineAndroidDrv as u32);
}
