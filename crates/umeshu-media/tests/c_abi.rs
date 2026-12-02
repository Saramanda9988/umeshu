//! Verifies `include/umeshu_media.h` compiles as strict C11 and matches Rust `#[repr(C)]` layouts.

use std::mem::{offset_of, size_of};
use std::path::PathBuf;
use std::process::Command;
use umeshu_media::abi::{
    UMESHU_MEDIA_ABI_VERSION, UmeshuDecoderCreateDesc, UmeshuMediaCaps, UmeshuMediaFrame,
    UmeshuMediaPacket, UmeshuVideoConvertDesc,
};

#[test]
fn c11_header_matches_rust_abi() {
    let manifest_dir = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    let include_dir = manifest_dir.join("include");
    let c_src = manifest_dir.join("tests/c_abi_check.c");
    let out_bin = std::env::temp_dir().join(format!(
        "umeshu_media_c_abi_check_{}",
        std::process::id()
    ));

    let compile = Command::new("cc")
        .args(["-std=c11", "-Wall", "-Wextra", "-Werror", "-I"])
        .arg(&include_dir)
        .arg(&c_src)
        .arg("-o")
        .arg(&out_bin)
        .output()
        .expect("invoke C compiler");
    assert!(
        compile.status.success(),
        "C11 compile failed:\n{}",
        String::from_utf8_lossy(&compile.stderr)
    );

    let run = Command::new(&out_bin).output().expect("run c_abi_check");
    let _ = std::fs::remove_file(&out_bin);
    assert!(run.status.success());

    let stdout = String::from_utf8(run.stdout).expect("utf-8 output");
    let expected = format!(
        concat!(
            "abi={}\n",
            "caps={},{}\n",
            "convert={},{},{},{}\n",
            "create={},{},{},{}\n",
            "packet={},{},{}\n",
            "frame={},{},{}\n"
        ),
        UMESHU_MEDIA_ABI_VERSION,
        size_of::<UmeshuMediaCaps>(),
        offset_of!(UmeshuMediaCaps, supported_codec_mask),
        size_of::<UmeshuVideoConvertDesc>(),
        offset_of!(UmeshuVideoConvertDesc, src_y),
        offset_of!(UmeshuVideoConvertDesc, dst),
        offset_of!(UmeshuVideoConvertDesc, dst_size),
        size_of::<UmeshuDecoderCreateDesc>(),
        offset_of!(UmeshuDecoderCreateDesc, input_format),
        offset_of!(UmeshuDecoderCreateDesc, output_format),
        offset_of!(UmeshuDecoderCreateDesc, codec_data),
        size_of::<UmeshuMediaPacket>(),
        offset_of!(UmeshuMediaPacket, flags),
        offset_of!(UmeshuMediaPacket, pts_100ns),
        size_of::<UmeshuMediaFrame>(),
        offset_of!(UmeshuMediaFrame, size),
        offset_of!(UmeshuMediaFrame, pts_100ns),
    );
    assert_eq!(stdout, expected);
}
