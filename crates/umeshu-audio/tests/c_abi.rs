//! Verify the C11 header (`include/umeshu_audio.h`) compiles cleanly with strict
//! warnings and matches Rust's `#[repr(C)]` layout, sizes, offsets, and constants.
#![cfg(any(target_os = "linux", target_os = "macos"))]

use core::mem::{align_of, offset_of, size_of};
use std::{path::Path, process::Command};
use umeshu_audio::{
    UMESHU_AUDIO_ABI_VERSION, UMESHU_AUDIO_FLAG_APPLY_VOLUME, UMESHU_AUDIO_FLAG_AUDIBLE,
    UMESHU_AUDIO_FLAG_LOOPING, UMESHU_AUDIO_FLAG_USE_COMMITTED, UMESHU_AUDIO_FMT_F32,
    UMESHU_AUDIO_FMT_S16, UMESHU_AUDIO_FMT_S24, UMESHU_AUDIO_FMT_S32, UMESHU_AUDIO_FMT_U8,
    UmeshuAudioMixDesc, umeshu_audio_abi_version,
};

#[test]
fn c11_header_layout_and_constants_match_rust() {
    let root = Path::new(env!("CARGO_MANIFEST_DIR"));
    let temp = Command::new("mktemp")
        .args(["-d"])
        .output()
        .expect("create scratch directory");
    assert!(temp.status.success());
    let dir = Path::new(std::str::from_utf8(&temp.stdout).unwrap().trim());
    let exe = dir.join("c_abi_check");

    let compiler = Command::new("cc")
        .args(["-std=c11", "-Wall", "-Wextra", "-Werror", "-I"])
        .arg(root.join("include"))
        .arg(root.join("tests/c_abi_check.c"))
        .arg("-o")
        .arg(&exe)
        .output()
        .expect("run host C compiler");
    assert!(
        compiler.status.success(),
        "C11 compilation failed:\n{}",
        String::from_utf8_lossy(&compiler.stderr)
    );

    let output = Command::new(&exe).output().expect("run c_abi_check");
    std::fs::remove_dir_all(dir).unwrap();
    assert!(
        output.status.success(),
        "c_abi_check failed:\n{}",
        String::from_utf8_lossy(&output.stderr)
    );

    let stdout = String::from_utf8(output.stdout).expect("valid UTF-8 stdout");
    let rust_offsets = [
        offset_of!(UmeshuAudioMixDesc, abi_version),
        offset_of!(UmeshuAudioMixDesc, flags),
        offset_of!(UmeshuAudioMixDesc, src_format),
        offset_of!(UmeshuAudioMixDesc, src_channels),
        offset_of!(UmeshuAudioMixDesc, src_block_align),
        offset_of!(UmeshuAudioMixDesc, dst_channels),
        offset_of!(UmeshuAudioMixDesc, frames),
        offset_of!(UmeshuAudioMixDesc, committed_len),
        offset_of!(UmeshuAudioMixDesc, committed_mixpos),
        offset_of!(UmeshuAudioMixDesc, main_len),
        offset_of!(UmeshuAudioMixDesc, sec_mixpos),
        offset_of!(UmeshuAudioMixDesc, _pad0),
        offset_of!(UmeshuAudioMixDesc, committed_buf),
        offset_of!(UmeshuAudioMixDesc, main_buf),
        offset_of!(UmeshuAudioMixDesc, dst_buf),
        offset_of!(UmeshuAudioMixDesc, freq_adjust_num),
        offset_of!(UmeshuAudioMixDesc, freq_adjust_den),
        offset_of!(UmeshuAudioMixDesc, freq_acc_num),
        offset_of!(UmeshuAudioMixDesc, vols),
        offset_of!(UmeshuAudioMixDesc, out_adv_samples),
        offset_of!(UmeshuAudioMixDesc, _pad1),
    ];

    let expected = format!(
        "abi_version={}\nfmt={},{},{},{},{}\nflags={},{},{},{}\nsize={}\nalign={}\noffsets={}\n",
        umeshu_audio_abi_version(),
        UMESHU_AUDIO_FMT_U8,
        UMESHU_AUDIO_FMT_S16,
        UMESHU_AUDIO_FMT_S24,
        UMESHU_AUDIO_FMT_S32,
        UMESHU_AUDIO_FMT_F32,
        UMESHU_AUDIO_FLAG_LOOPING,
        UMESHU_AUDIO_FLAG_USE_COMMITTED,
        UMESHU_AUDIO_FLAG_APPLY_VOLUME,
        UMESHU_AUDIO_FLAG_AUDIBLE,
        size_of::<UmeshuAudioMixDesc>(),
        align_of::<UmeshuAudioMixDesc>(),
        rust_offsets
            .iter()
            .map(usize::to_string)
            .collect::<Vec<_>>()
            .join(","),
    );
    assert_eq!(UMESHU_AUDIO_ABI_VERSION, umeshu_audio_abi_version());
    assert_eq!(stdout, expected);
}
