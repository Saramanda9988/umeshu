//! 脏区跟踪器的 C 接口测试。

use std::ptr::{null, null_mut};
use umeshu_display::damage::{DamageStats, FrameDecision, PixelRect};
use umeshu_display::ffi::*;

#[test]
fn damage_tracker_plans_frames_and_reports_stats() {
    let mut d = FrameDecision::default();
    let mut stats = DamageStats::default();
    let (mut w, mut h) = (0, 0);
    // SAFETY: 句柄独占使用并释放一次，各输出变量独立且可写。
    unsafe {
        let t = umeshu_display_damage_tracker_new(2);
        assert!(!t.is_null());
        assert_eq!(
            umeshu_display_damage_tracker_reconfigure(t, 80, 48, UMESHU_DISPLAY_UPSCALER_FSR1, 1),
            1
        );
        assert_eq!(
            umeshu_display_damage_tracker_output_size(t, &mut w, &mut h),
            1
        );
        assert_eq!((w, h), (160, 96));
        assert_eq!(
            umeshu_display_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &mut d),
            1
        );
        assert_eq!(d.action as u32, UMESHU_DISPLAY_ACTION_FULL_FRAME);
        assert_eq!(d.output_copy_rect, PixelRect::full(w, h));
        assert_eq!(
            (d.output_slot, d.scale_factor, d.expand_radius_tiles),
            (0, 2, 1)
        );
        assert_eq!(
            umeshu_display_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &mut d),
            1
        );
        assert_eq!(d.action as u32, UMESHU_DISPLAY_ACTION_SKIP);
        assert!(d.output_copy_rect.is_empty());

        assert_eq!(umeshu_display_damage_tracker_set_dedup(t, 0), 1);
        assert_eq!(
            umeshu_display_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &mut d),
            1
        );
        assert_eq!(d.action as u32, UMESHU_DISPLAY_ACTION_INCREMENTAL);
        assert_eq!(d.output_slot, 1);
        assert_eq!(
            umeshu_display_damage_tracker_plan_frame(t, 1, 0, 0, 0, 0, &mut d),
            1
        );
        assert_eq!(d.output_damage_rect, PixelRect::full(20, 20));
        assert_eq!(umeshu_display_damage_tracker_get_stats(t, &mut stats), 1);
        assert_eq!(
            stats,
            DamageStats {
                deduplicated_frames: 1,
                incremental_frames: 2,
                full_frames: 1,
                last_dirty_tiles: 1,
                last_total_tiles: 60,
            }
        );

        assert_eq!(
            umeshu_display_damage_tracker_set_upscaler(t, UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST),
            1
        );
        assert_eq!(
            umeshu_display_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &mut d),
            1
        );
        assert_eq!(d.action as u32, UMESHU_DISPLAY_ACTION_FULL_FRAME);
        assert_eq!(umeshu_display_damage_tracker_invalidate(t), 1);
        assert_eq!(
            umeshu_display_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &mut d),
            1
        );
        assert_eq!(d.action as u32, UMESHU_DISPLAY_ACTION_FULL_FRAME);
        assert_eq!(
            umeshu_display_damage_tracker_set_upscaler(t, UMESHU_DISPLAY_UPSCALER_OFF),
            1
        );
        assert_eq!(
            umeshu_display_damage_tracker_output_size(t, &mut w, &mut h),
            1
        );
        assert_eq!((w, h), (80, 48));
        umeshu_display_damage_tracker_free(t);
    }
}

#[test]
fn damage_tracker_rejects_invalid_calls_without_advancing() {
    let mut d = FrameDecision::default();
    let mut stats = DamageStats::default();
    let (mut w, mut h) = (42, 43);
    // SAFETY: 仅传入空指针、独占的有效句柄或独立可写的输出变量。
    unsafe {
        umeshu_display_damage_tracker_free(null_mut());
        assert_eq!(
            umeshu_display_damage_tracker_reconfigure(null_mut(), 8, 8, 0, 1),
            0
        );
        assert_eq!(umeshu_display_damage_tracker_set_upscaler(null_mut(), 1), 0);
        assert_eq!(umeshu_display_damage_tracker_set_dedup(null_mut(), 1), 0);
        assert_eq!(umeshu_display_damage_tracker_invalidate(null_mut()), 0);
        assert_eq!(
            umeshu_display_damage_tracker_output_size(null(), &mut w, &mut h),
            0
        );
        assert_eq!(
            umeshu_display_damage_tracker_get_stats(null(), &mut stats),
            0
        );
        assert_eq!(
            umeshu_display_damage_tracker_plan_frame(null_mut(), 0, 0, 0, 0, 0, &mut d),
            0
        );

        let t = umeshu_display_damage_tracker_new(u32::MAX);
        assert_eq!(
            umeshu_display_damage_tracker_output_size(t, &mut w, &mut h),
            0
        );
        assert_eq!(
            umeshu_display_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &mut d),
            0
        );
        assert_eq!(
            umeshu_display_damage_tracker_reconfigure(t, 80, 48, 0, 0),
            1
        );
        assert_eq!(umeshu_display_damage_tracker_reconfigure(t, 0, 8, 1, 1), 0);
        assert_eq!(umeshu_display_damage_tracker_reconfigure(t, 8, 8, 3, 1), 0);
        assert_eq!(umeshu_display_damage_tracker_set_upscaler(t, u32::MAX), 0);
        assert_eq!(
            umeshu_display_damage_tracker_output_size(t, null_mut(), &mut h),
            0
        );
        assert_eq!(
            umeshu_display_damage_tracker_output_size(t, &mut w, null_mut()),
            0
        );
        assert_eq!((w, h), (42, 43));
        assert_eq!(umeshu_display_damage_tracker_get_stats(t, null_mut()), 0);
        assert_eq!(
            umeshu_display_damage_tracker_plan_frame(t, 1, 0, 0, 0, 0, null_mut()),
            0
        );
        assert_eq!(umeshu_display_damage_tracker_get_stats(t, &mut stats), 1);
        assert_eq!(stats, DamageStats::default());
        for i in 0..=8 {
            assert_eq!(
                umeshu_display_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &mut d),
                1
            );
            assert_eq!(d.output_slot, i % 8);
            assert_eq!(d.output_copy_rect, PixelRect::full(80, 48));
        }
        umeshu_display_damage_tracker_free(t);
    }
}

#[cfg(any(target_os = "linux", target_os = "macos"))]
fn parse_json_string_array(slice: &str) -> Vec<String> {
    let mut out = Vec::new();
    let mut chars = slice.chars();
    while let Some(c) = chars.next() {
        match c {
            ']' => break,
            '"' => {
                let mut value = String::new();
                while let Some(ch) = chars.next() {
                    match ch {
                        '"' => break,
                        '\\' => match chars.next() {
                            Some('"') => value.push('"'),
                            Some('\\') => value.push('\\'),
                            Some('/') => value.push('/'),
                            Some(other) => value.push(other),
                            None => break,
                        },
                        other => value.push(other),
                    }
                }
                out.push(value);
            }
            _ => {}
        }
    }
    out
}

#[cfg(any(target_os = "linux", target_os = "macos"))]
fn find_display_cdylib() -> std::path::PathBuf {
    use std::{path::PathBuf, process::Command};

    // Cargo reports the real cdylib path even with per-unit build directories.
    let profile = if cfg!(debug_assertions) {
        "dev"
    } else {
        "release"
    };
    let build = Command::new(env!("CARGO"))
        .current_dir(env!("CARGO_MANIFEST_DIR"))
        .args([
            "build",
            "--offline",
            "--locked",
            "-p",
            "umeshu-display",
            "--lib",
            "--profile",
            profile,
            "--message-format=json-render-diagnostics",
        ])
        .output()
        .expect("build umeshu-display cdylib");
    assert!(
        build.status.success(),
        "{}",
        String::from_utf8_lossy(&build.stderr)
    );
    let stdout = String::from_utf8(build.stdout).expect("cargo json output is valid UTF-8");
    for line in stdout.lines() {
        if !line.contains("\"compiler-artifact\"") || !line.contains("\"umeshu_display\"") {
            continue;
        }
        if let Some((_, rest)) = line.split_once("\"filenames\":")
            && let Some((_, items)) = rest.split_once('[')
        {
            for path in parse_json_string_array(items) {
                if path.ends_with(std::env::consts::DLL_SUFFIX) {
                    return PathBuf::from(path);
                }
            }
        }
    }
    panic!("umeshu_display cdylib not found in cargo build output");
}

#[cfg(any(target_os = "linux", target_os = "macos"))]
#[test]
fn c11_client_links_and_calls_display_library() {
    use std::{fs, path::Path, process::Command};

    let library = find_display_cdylib();
    let lib_dir = library.parent().unwrap();
    let dir = Path::new(env!("CARGO_TARGET_TMPDIR"));
    fs::create_dir_all(dir).unwrap();
    let exe = dir.join(format!("umeshu_display_abi_{}", std::process::id()));
    let source = exe.with_extension("c");
    fs::write(
        &source,
        r#"
#include "umeshu_display.h"
#include <assert.h>

_Static_assert(UMESHU_DISPLAY_TILE_SIZE == 8, "tile size");
_Static_assert(sizeof(struct umeshu_display_rect) == 16, "rectangle size");
_Static_assert(sizeof(struct umeshu_display_decision) == 88, "decision size");
_Static_assert(sizeof(struct umeshu_display_stats) == 32, "statistics size");

int main(void) {
    UmeshuDisplayDamageTracker *t = umeshu_display_damage_tracker_new(2);
    struct umeshu_display_decision d;
    struct umeshu_display_stats stats;
    uint32_t w, h;
    assert(t != NULL);
    assert(umeshu_display_damage_tracker_reconfigure(t, 80, 48, UMESHU_DISPLAY_UPSCALER_FSR1, 1));
    assert(umeshu_display_damage_tracker_output_size(t, &w, &h));
    assert(w == 160 && h == 96);
    assert(umeshu_display_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &d));
    assert(d.action == UMESHU_DISPLAY_ACTION_FULL_FRAME && d.output_slot == 0);
    assert(d.output_copy_rect.width == w && d.output_copy_rect.height == h);
    assert(umeshu_display_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &d));
    assert(d.action == UMESHU_DISPLAY_ACTION_SKIP);
    assert(umeshu_display_damage_tracker_set_dedup(t, 0));
    assert(umeshu_display_damage_tracker_plan_frame(t, 1, 2, 3, 2, 3, &d));
    assert(d.action == UMESHU_DISPLAY_ACTION_INCREMENTAL && d.output_slot == 1);
    assert(d.input_damage.x == 16 && d.input_damage.y == 24);
    assert(d.expanded_input_damage.width == 12 && d.output_damage_rect.height == h);
    assert(umeshu_display_damage_tracker_get_stats(t, &stats));
    assert(stats.full_frames == 1 && stats.deduplicated_frames == 1 && stats.incremental_frames == 1);
    assert(stats.last_dirty_tiles == 1 && stats.last_total_tiles == 60);
    assert(umeshu_display_damage_tracker_set_upscaler(t, UMESHU_DISPLAY_UPSCALER_ANIME4K_FAST));
    assert(umeshu_display_damage_tracker_invalidate(t));
    assert(umeshu_display_damage_tracker_set_upscaler(t, UMESHU_DISPLAY_UPSCALER_OFF));
    assert(!umeshu_display_damage_tracker_set_retained_output(NULL, 1));
    assert(umeshu_display_damage_tracker_set_retained_output(t, 1));
    assert(umeshu_display_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &d));
    assert(d.action == UMESHU_DISPLAY_ACTION_FULL_FRAME);
    assert(umeshu_display_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &d));
    assert(d.action == UMESHU_DISPLAY_ACTION_INCREMENTAL && d.output_copy_rect.width == 80);
    assert(umeshu_display_plan_output_damage_rects(t, 0, NULL, 0) == 0);
    assert(umeshu_display_damage_tracker_plan_frame(t, 1, 2, 3, 2, 3, &d));
    assert(umeshu_display_damage_tracker_set_retained_output(t, 1));
    assert(umeshu_display_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &d));
    assert(d.action == UMESHU_DISPLAY_ACTION_INCREMENTAL && !d.output_damage_rect.width);
    assert(d.output_copy_rect.x == 16 && d.output_copy_rect.y == 24 &&
           d.output_copy_rect.width == 8 && d.output_copy_rect.height == 8);
    assert(umeshu_display_damage_tracker_set_dedup(t, 1));
    assert(umeshu_display_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &d));
    assert(d.action == UMESHU_DISPLAY_ACTION_SKIP);
    assert(umeshu_display_damage_tracker_set_retained_output(t, 0));
    assert(umeshu_display_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &d));
    assert(d.action == UMESHU_DISPLAY_ACTION_FULL_FRAME);
    assert(umeshu_display_damage_tracker_reconfigure(t, 1280, 8, UMESHU_DISPLAY_UPSCALER_FSR1, 1));
    assert(umeshu_display_damage_tracker_plan_frame(t, 0, 0, 0, 0, 0, &d));
    uint32_t bits[5] = {1, 0, 0, 0, 1u << 31};
    struct umeshu_display_rect rects[UMESHU_DISPLAY_MAX_DAMAGE_RECTS] = {0};
    assert(!umeshu_display_damage_tracker_plan_bitmap(t, bits, 4, &d));
    assert(umeshu_display_damage_tracker_plan_bitmap(t, bits, 5, &d));
    assert(d.action == UMESHU_DISPLAY_ACTION_INCREMENTAL && d.dirty_tiles == 2);
    assert(umeshu_display_plan_output_damage_rects(t, 0, NULL, 0) == 2);
    assert(umeshu_display_plan_output_damage_rects(t, 0, rects, 1) == 2 && rects[0].width == 0);
    assert(umeshu_display_plan_output_damage_rects(t, 0, rects, 8) == 2);
    assert(rects[0].width == 32 && rects[1].x == 2528);
    assert(umeshu_display_plan_output_damage_rects(t, 1, rects, 8) == 1 && rects[0].width == 2560);
    assert(umeshu_display_set_video_hint(t, 1));
    assert(umeshu_display_effective_upscaler(t) == UMESHU_DISPLAY_UPSCALER_BILINEAR);
    assert(umeshu_display_damage_tracker_plan_bitmap(t, bits, 5, &d));
    assert(d.action == UMESHU_DISPLAY_ACTION_FULL_FRAME);
    assert(umeshu_display_set_video_hint(t, 0));
    assert(umeshu_display_effective_upscaler(t) == UMESHU_DISPLAY_UPSCALER_FSR1);
    umeshu_display_damage_tracker_free(t);
    return 0;
}
"#,
    ).unwrap();

    let compile = Command::new("cc")
        .args(["-std=c11", "-Wall", "-Wextra", "-Werror", "-I"])
        .arg(Path::new(env!("CARGO_MANIFEST_DIR")).join("include"))
        .arg(&source)
        .arg(&library)
        .arg(format!("-Wl,-rpath,{}", lib_dir.display()))
        .arg("-o")
        .arg(&exe)
        .output()
        .expect("compile and link C11 display client");
    fs::remove_file(source).unwrap();
    assert!(
        compile.status.success(),
        "{}",
        String::from_utf8_lossy(&compile.stderr)
    );
    let run = Command::new(&exe).output().expect("run C11 display client");
    fs::remove_file(exe).unwrap();
    assert!(
        run.status.success(),
        "{}",
        String::from_utf8_lossy(&run.stderr)
    );
}
