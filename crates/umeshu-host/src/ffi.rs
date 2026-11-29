//! 供 C 与 Android 原生调用方使用的宿主会话接口。

use crate::geometry::Size;
use crate::session::{AckDisposition, HostSession};
use std::ffi::{CStr, CString, c_char};
use std::fmt::Write;
use std::path::Path;
use umeshu_profile::{
    EngineKind, ExecutableArch, GraphicsPath, LaunchProfile, ProfileError, TextLocale,
};
use umeshu_protocol::{
    SURFACE_FLAG_USE_TURNIP, SurfaceAckPayload, SurfaceBackend, SurfaceDeliveredPayload,
    SurfaceDeliveryMode, SurfaceReleasePayload, SurfaceReleaseReason,
};

/// C 侧不透明的会话句柄，由创建函数分配并由释放函数回收。
pub struct UmeshuHostSession(HostSession);

/// 使用游戏内容的像素尺寸创建会话。
#[unsafe(no_mangle)]
pub extern "C" fn umeshu_host_session_new(
    content_w: u32,
    content_h: u32,
) -> *mut UmeshuHostSession {
    Box::into_raw(Box::new(UmeshuHostSession(HostSession::new(Size::new(
        content_w, content_h,
    )))))
}

/// 释放会话；允许传入空指针。
///
/// # Safety
/// 非空指针必须来自创建函数，且没有其他调用正在使用该句柄；每个句柄只能释放一次。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_session_free(session: *mut UmeshuHostSession) {
    if !session.is_null() {
        // SAFETY: 调用方交还由 Box::into_raw 转出的唯一句柄。
        drop(unsafe { Box::from_raw(session) });
    }
}

/// 更新内容尺寸与当前视口。成功返回 1，空句柄或零尺寸返回 0。
///
/// # Safety
/// 非空句柄须有效且由本次调用独占。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_session_set_content_size(
    session: *mut UmeshuHostSession,
    content_w: u32,
    content_h: u32,
) -> i32 {
    // SAFETY: 调用方保证非空句柄有效且独占。
    let Some(session) = (unsafe { session.as_mut() }) else {
        return 0;
    };
    let size = Size::new(content_w, content_h);
    if size.is_empty() {
        return 0;
    }
    session.0.set_content_size(size);
    1
}

/// 更新视图尺寸，将目标矩形按 `[x, y, 宽, 高]` 写出；成功返回 1，否则返回 0。
///
/// # Safety
/// 非空句柄须有效且由本次调用独占。非空输出须指向独立、对齐、可写的四个连续整数。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_session_set_view_size(
    session: *mut UmeshuHostSession,
    view_w: u32,
    view_h: u32,
    out_rect4: *mut i32,
) -> i32 {
    // SAFETY: 调用方保证非空句柄有效且独占。
    let Some(session) = (unsafe { session.as_mut() }) else {
        return 0;
    };
    if out_rect4.is_null() {
        return 0;
    }
    let Some(rect) = session.0.set_view_size(Size::new(view_w, view_h)) else {
        return 0;
    };
    let (Ok(width), Ok(height)) = (i32::try_from(rect.width), i32::try_from(rect.height)) else {
        return 0;
    };
    // SAFETY: 输出区域可容纳完整的四元素数组且满足 i32 对齐。
    unsafe {
        out_rect4
            .cast::<[i32; 4]>()
            .write([rect.x, rect.y, width, height])
    };
    1
}

/// 写出触点对应的内容坐标与色块编号；成功返回 1，无有效映射或参数为空返回 0。
///
/// # Safety
/// 非空句柄须有效且在调用期间没有写入。非空输出须分别指向独立、对齐、可写的整数。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_session_map_touch(
    session: *const UmeshuHostSession,
    view_x: f32,
    view_y: f32,
    out_cx: *mut i32,
    out_cy: *mut i32,
    out_tile: *mut i32,
) -> i32 {
    // SAFETY: 调用方保证非空句柄在读取期间有效。
    let Some(session) = (unsafe { session.as_ref() }) else {
        return 0;
    };
    if out_cx.is_null() || out_cy.is_null() || out_tile.is_null() {
        return 0;
    }
    let Some((x, y, tile)) = session.0.map_touch(view_x, view_y) else {
        return 0;
    };
    // SAFETY: 三个输出均非空，调用方保证它们分别可写。
    unsafe {
        out_cx.write(x);
        out_cy.write(y);
        out_tile.write(tile);
    }
    1
}

/// 生成新一代窗口的交付负载；成功返回 0，参数无效或代号耗尽返回负值。
///
/// # Safety
/// 非空句柄须有效且独占；非空输出须指向独立、对齐且可写的完整协议结构体空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_session_begin_surface(
    session: *mut UmeshuHostSession,
    view_w: u32,
    view_h: u32,
    producer: u32,
    delivery_mode: u32,
    flags: u32,
    out_payload: *mut SurfaceDeliveredPayload,
) -> i32 {
    // SAFETY: 调用方保证非空句柄有效且独占。
    let Some(session) = (unsafe { session.as_mut() }) else {
        return -1;
    };
    let (Some(producer), Some(mode)) = (
        SurfaceBackend::from_raw(producer),
        SurfaceDeliveryMode::from_raw(delivery_mode),
    ) else {
        return -1;
    };
    if out_payload.is_null() || session.0.current_generation() == u32::MAX {
        return -1;
    }
    let payload = session.0.begin_surface(
        Size::new(view_w, view_h),
        producer,
        mode,
        flags & SURFACE_FLAG_USE_TURNIP != 0,
    );
    // SAFETY: 已检查输出非空，调用方提供完整负载的写入空间。
    unsafe { out_payload.write(payload) };
    0
}

/// 写出释放负载时返回 1，已分离时返回 0，参数无效时返回负值。
///
/// # Safety
/// 非空句柄须有效且独占；非空输出须指向独立、对齐且可写的完整协议结构体空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_session_begin_release(
    session: *mut UmeshuHostSession,
    reason: u32,
    out_payload: *mut SurfaceReleasePayload,
) -> i32 {
    // SAFETY: 调用方保证非空句柄有效且独占。
    let Some(session) = (unsafe { session.as_mut() }) else {
        return -1;
    };
    let Some(reason) = SurfaceReleaseReason::from_raw(reason) else {
        return -1;
    };
    if out_payload.is_null() {
        return -1;
    }
    let Some(payload) = session.0.begin_release(reason) else {
        return 0;
    };
    // SAFETY: 已检查输出非空，调用方提供完整负载的写入空间。
    unsafe { out_payload.write(payload) };
    1
}

/// 接受当前代确认返回 1，丢弃旧代确认返回 2，参数或确认无效返回负值。
///
/// # Safety
/// 非空句柄须有效且独占；非空确认指针须指向独立、对齐且已初始化的可读负载。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_session_handle_ack(
    session: *mut UmeshuHostSession,
    ack: *const SurfaceAckPayload,
) -> i32 {
    // SAFETY: 调用方保证两个非空指针有效、互不重叠，句柄可独占访问。
    let (Some(session), Some(ack)) = (unsafe { (session.as_mut(), ack.as_ref()) }) else {
        return -1;
    };
    match session.0.handle_surface_ack(*ack) {
        AckDisposition::Accepted { .. } => 1,
        AckDisposition::IgnoredStale { .. } => 2,
        AckDisposition::InvalidState(_) => -1,
    }
}

/// 返回最近交付的窗口代号，空指针或尚未交付时返回 0。
///
/// # Safety
/// 非空句柄须有效且在调用期间没有写入。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_session_current_generation(
    session: *const UmeshuHostSession,
) -> u32 {
    // SAFETY: 调用方保证非空句柄在读取期间有效。
    unsafe { session.as_ref() }.map_or(0, |session| session.0.current_generation())
}

fn json_string(text: &str) -> String {
    let mut out = String::from("\"");
    for ch in text.chars() {
        match ch {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\0'..='\u{1f}' => write!(out, "\\u{:04x}", u32::from(ch)).unwrap(),
            _ => out.push(ch),
        }
    }
    out.push('"');
    out
}

fn profile_json(profile: &LaunchProfile) -> CString {
    let arch = match profile.arch {
        ExecutableArch::X86 => "x86",
        ExecutableArch::X64 => "x64",
    };
    let engine = match profile.engine {
        EngineKind::Kirikiri => "kirikiri",
        EngineKind::SiglusEngine => "siglus",
        EngineKind::Bgi => "bgi",
        EngineKind::Artemis => "artemis",
        EngineKind::CatSystem2 => "cat_system2",
        EngineKind::UnityMono => "unity_mono",
        EngineKind::UnityIl2Cpp => "unity_il2cpp",
        EngineKind::GenericWindows => "generic_windows",
    };
    let locale = match profile.locale {
        TextLocale::JapaneseShiftJis => "ja_jp_sjis",
        TextLocale::SimplifiedChineseGbk => "zh_cn_gbk",
        TextLocale::Utf8 => "utf8",
    };
    let graphics = match profile.graphics {
        GraphicsPath::GdiDirtySurface => "gdi_dirty_surface",
        GraphicsPath::CncDdraw => "cnc_ddraw",
        GraphicsPath::DxvkVulkan => "dxvk_vulkan",
    };
    let mut overrides = Vec::new();
    let mut wine_overrides = Vec::new();
    for item in &profile.dll_overrides {
        overrides.push(format!(
            r#"{{"dll":{},"mode":{}}}"#,
            json_string(&item.dll_name),
            json_string(item.mode)
        ));
        let mode = match item.mode {
            "native,builtin" => "n,b",
            mode => mode,
        };
        wine_overrides.push(format!("{}={mode}", item.dll_name));
    }
    let args = profile
        .extra_args
        .iter()
        .map(|s| json_string(s))
        .collect::<Vec<_>>();
    let json = format!(
        concat!(
            r#"{{"executable":{},"arch":"{}","engine":"{}","locale":"{}","wine_lc_all":{},"codepage":{},"#,
            r#""graphics":"{}","dll_overrides":[{}],"winedlloverrides":{},"extra_args":[{}],"#,
            r#""fex_tso_enabled":{},"busy_wait_throttle":{},"prefer_turnip_driver":{}}}"#
        ),
        json_string(&profile.executable.to_string_lossy()),
        arch,
        engine,
        locale,
        json_string(profile.locale.wine_lc_all()),
        profile.locale.codepage(),
        graphics,
        overrides.join(","),
        json_string(&wine_overrides.join(";")),
        args.join(","),
        profile.fex_tso_enabled,
        profile.busy_wait_throttle,
        profile.prefer_turnip_driver,
    );
    CString::new(json).expect("JSON string literals escape NUL")
}

/// 扫描游戏目录。成功返回 0，参数无效、未找到主程序或 I/O 失败分别返回 -1、-2、-3。
///
/// # Safety
/// 非空路径须指向以 NUL 结尾的可读字符串，非空输出须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_profile_detect_dir_json(
    game_dir: *const c_char,
    out_json: *mut *mut c_char,
) -> i32 {
    if out_json.is_null() {
        return -1;
    }
    // SAFETY: 输出可写，初始值可以未初始化。
    unsafe { out_json.write(std::ptr::null_mut()) };
    if game_dir.is_null() {
        return -1;
    }
    // SAFETY: 调用方保证路径字符串有效且以 NUL 结尾。
    let Ok(dir) = (unsafe { CStr::from_ptr(game_dir) }).to_str() else {
        return -1;
    };
    if dir.is_empty() {
        return -1;
    }
    match umeshu_profile::detect_directory(Path::new(dir)) {
        Ok(profile) => {
            // SAFETY: 输出指针有效，调用方取得字符串所有权。
            unsafe { out_json.write(profile_json(&profile).into_raw()) };
            0
        }
        Err(ProfileError::NoExecutableFound) => -2,
        Err(ProfileError::Io(_)) => -3,
    }
}

/// 释放检测函数分配的字符串，允许传入空指针。
///
/// # Safety
/// 非空指针须原样来自检测函数，字符串长度须保持不变，每个字符串只能释放一次。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_free_string(ptr: *mut c_char) {
    if !ptr.is_null() {
        // SAFETY: 调用方交还 CString::into_raw 转出的字符串。
        drop(unsafe { CString::from_raw(ptr) });
    }
}

/// 返回 PE 架构位数；未知或无效的头部返回 0。
///
/// # Safety
/// 非空指针须指向同一分配中连续可读的 `len` 个字节。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_profile_parse_pe_arch(header: *const u8, len: usize) -> i32 {
    if header.is_null() || len > isize::MAX as usize {
        return 0;
    }
    // SAFETY: 已检查指针非空且长度可表示，调用方保证缓冲区可读。
    match umeshu_profile::parse_pe_arch(unsafe { std::slice::from_raw_parts(header, len) }) {
        Some(ExecutableArch::X86) => 32,
        Some(ExecutableArch::X64) => 64,
        None => 0,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::{mem::MaybeUninit, path::Path, process::Command, ptr};
    use umeshu_protocol::SurfaceAckState;

    #[test]
    fn public_header_compiles_as_c11() {
        let root = Path::new(env!("CARGO_MANIFEST_DIR"));
        let result = Command::new("cc")
            .current_dir(root)
            .args([
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                "-fsyntax-only",
                "-I../umeshu-protocol/include",
                "-x",
                "c",
                "include/umeshu_host.h",
            ])
            .output()
            .expect("运行 C 编译器");
        assert!(
            result.status.success(),
            "{}",
            String::from_utf8_lossy(&result.stderr)
        );
    }

    #[test]
    fn content_resize_updates_viewport_and_input() {
        let session = umeshu_host_session_new(1, 1);
        let mut rect = [0; 4];
        let (mut x, mut y, mut tile) = (0, 0, 0);
        // SAFETY: 句柄独占使用，输出变量独立可写。
        unsafe {
            assert_eq!(
                umeshu_host_session_set_content_size(ptr::null_mut(), 10, 10),
                0
            );
            assert_eq!(umeshu_host_session_set_content_size(session, 100, 100), 1);
            assert_eq!(
                umeshu_host_session_set_view_size(session, 200, 100, rect.as_mut_ptr()),
                1
            );
            assert_eq!(rect, [50, 0, 100, 100]);
            assert_eq!(umeshu_host_session_set_content_size(session, 400, 200), 1);
            for (w, h) in [(0, 200), (400, 0)] {
                assert_eq!(umeshu_host_session_set_content_size(session, w, h), 0);
            }
            assert_eq!(
                umeshu_host_session_map_touch(session, 125.0, 25.0, &mut x, &mut y, &mut tile),
                1
            );
            assert_eq!((x, y, tile), (250, 50, 6));
            assert_eq!(
                umeshu_host_session_set_view_size(session, 200, 100, rect.as_mut_ptr()),
                1
            );
            assert_eq!(rect, [0, 0, 200, 100]);
            umeshu_host_session_free(session);
        }
    }

    fn pe(machine: u16) -> [u8; 0x56] {
        let mut bytes = [0; 0x56];
        bytes[..2].copy_from_slice(b"MZ");
        bytes[0x3c..0x40].copy_from_slice(&0x50u32.to_le_bytes());
        bytes[0x50..0x54].copy_from_slice(b"PE\0\0");
        bytes[0x54..].copy_from_slice(&machine.to_le_bytes());
        bytes
    }

    #[test]
    fn c_pe_arch_recognizes_supported_machines() {
        // SAFETY: 每个缓冲区在调用期间可读。
        unsafe {
            for (machine, expected) in [(0x014c, 32), (0x8664, 64), (0xaa64, 0)] {
                let bytes = pe(machine);
                assert_eq!(
                    umeshu_profile_parse_pe_arch(bytes.as_ptr(), bytes.len()),
                    expected
                );
                assert_eq!(
                    umeshu_profile_parse_pe_arch(bytes.as_ptr(), bytes.len() - 1),
                    0
                );
            }
            assert_eq!(umeshu_profile_parse_pe_arch(ptr::null(), 42), 0);
        }
    }

    fn with_game_dir(test: impl FnOnce(&Path)) {
        let temp = Command::new("mktemp").arg("-d").output().unwrap();
        assert!(temp.status.success());
        let dir = Path::new(std::str::from_utf8(&temp.stdout).unwrap().trim_end());
        test(dir);
        std::fs::remove_dir_all(dir).unwrap();
    }

    fn detect(dir: &Path) -> Result<String, i32> {
        let path = CString::new(dir.to_str().unwrap()).unwrap();
        let mut out = ptr::dangling_mut();
        // SAFETY: 路径与输出有效，成功后先复制字符串再释放。
        unsafe {
            let status = umeshu_profile_detect_dir_json(path.as_ptr(), &mut out);
            if status != 0 {
                assert!(out.is_null());
                return Err(status);
            }
            assert!(!out.is_null());
            let json = CStr::from_ptr(out).to_str().unwrap().to_owned();
            umeshu_host_free_string(out);
            Ok(json)
        }
    }

    #[test]
    fn c_profile_detects_kirikiri_launcher_and_proxy() {
        with_game_dir(|dir| {
            for name in ["game.exe", "chs.exe"] {
                std::fs::write(dir.join(name), pe(0x014c)).unwrap();
            }
            for name in ["data.xp3", "version.dll"] {
                std::fs::write(dir.join(name), []).unwrap();
            }
            assert_eq!(
                detect(dir).unwrap(),
                concat!(
                    r#"{"executable":"chs.exe","arch":"x86","engine":"kirikiri","locale":"zh_cn_gbk","#,
                    r#""wine_lc_all":"zh_CN.UTF-8","codepage":936,"graphics":"cnc_ddraw","#,
                    r#""dll_overrides":[{"dll":"version","mode":"native,builtin"},{"dll":"ddraw","mode":"native,builtin"}],"#,
                    r#""winedlloverrides":"version=n,b;ddraw=n,b","extra_args":[],"#,
                    r#""fex_tso_enabled":false,"busy_wait_throttle":false,"prefer_turnip_driver":false}"#
                )
            );
        });
    }

    #[test]
    fn c_profile_detects_unity_and_escapes_executable() {
        with_game_dir(|dir| {
            std::fs::create_dir(dir.join("bin")).unwrap();
            std::fs::write(dir.join("bin/星\"\\\n\t\u{1f}.exe"), pe(0x8664)).unwrap();
            for name in ["UnityPlayer.dll", "GameAssembly.dll"] {
                std::fs::write(dir.join(name), []).unwrap();
            }
            assert_eq!(
                detect(dir).unwrap(),
                concat!(
                    r#"{"executable":"bin/星\"\\\u000a\u0009\u001f.exe","arch":"x64","engine":"unity_il2cpp","#,
                    r#""locale":"utf8","wine_lc_all":"en_US.UTF-8","codepage":65001,"graphics":"dxvk_vulkan","#,
                    r#""dll_overrides":[{"dll":"d3d9","mode":"native,builtin"},{"dll":"d3d11","mode":"native,builtin"},{"dll":"dxgi","mode":"native,builtin"}],"#,
                    r#""winedlloverrides":"d3d9=n,b;d3d11=n,b;dxgi=n,b","extra_args":["-force-d3d11"],"#,
                    r#""fex_tso_enabled":true,"busy_wait_throttle":false,"prefer_turnip_driver":false}"#
                )
            );
        });
    }

    #[test]
    fn c_profile_reports_errors_and_clears_output() {
        with_game_dir(|dir| {
            assert_eq!(detect(dir), Err(-2));
            assert_eq!(detect(&dir.join("missing")), Err(-3));
        });
        // SAFETY: 非空路径均以 NUL 结尾，输出在调用期间可写。
        unsafe {
            for path in [ptr::null(), c"".as_ptr(), c"\xff".as_ptr()] {
                let mut out = ptr::dangling_mut();
                assert_eq!(umeshu_profile_detect_dir_json(path, &mut out), -1);
                assert!(out.is_null());
            }
            assert_eq!(
                umeshu_profile_detect_dir_json(c".".as_ptr(), ptr::null_mut()),
                -1
            );
            umeshu_host_free_string(ptr::null_mut());
        }
    }

    #[test]
    fn c_session_outputs_and_status_codes() {
        let session = umeshu_host_session_new(100, 100);
        let mut rect = [-1; 4];
        let (mut x, mut y, mut tile) = (-1, -1, -1);
        let mut delivered = MaybeUninit::uninit();
        let mut release = MaybeUninit::uninit();
        let gdi = SurfaceBackend::GdiWindowSurface as u32;
        let mode = SurfaceDeliveryMode::BinderJavaSurface as u32;
        let destroyed = SurfaceReleaseReason::Destroyed as u32;
        // SAFETY: 句柄仅在本线程使用并最终释放一次；各输出独立且对齐，成功写入后才读取。
        unsafe {
            assert_eq!(
                umeshu_host_session_map_touch(session, 50.0, 50.0, &mut x, &mut y, &mut tile),
                0
            );
            assert_eq!(
                umeshu_host_session_set_view_size(session, 200, 100, rect.as_mut_ptr()),
                1
            );
            assert_eq!(rect, [50, 0, 100, 100]);
            assert_eq!(
                umeshu_host_session_map_touch(session, 125.0, 25.0, &mut x, &mut y, &mut tile),
                1
            );
            assert_eq!((x, y, tile), (75, 25, 7));
            assert_eq!(
                umeshu_host_session_begin_release(session, destroyed, release.as_mut_ptr()),
                0
            );
            for (producer, delivery, out) in [
                (0, mode, delivered.as_mut_ptr()),
                (gdi, 0, delivered.as_mut_ptr()),
                (gdi, mode, ptr::null_mut()),
            ] {
                assert!(
                    umeshu_host_session_begin_surface(
                        session, 200, 100, producer, delivery, 0, out
                    ) < 0
                );
                assert_eq!(umeshu_host_session_current_generation(session), 0);
            }
            assert_eq!(
                umeshu_host_session_begin_surface(
                    session,
                    200,
                    100,
                    gdi,
                    mode,
                    SURFACE_FLAG_USE_TURNIP,
                    delivered.as_mut_ptr()
                ),
                0
            );
            let payload = delivered.assume_init();
            assert_eq!(
                (payload.surface_generation, payload.flags),
                (1, SURFACE_FLAG_USE_TURNIP)
            );
            let mut ack = SurfaceAckPayload {
                window_id: payload.window_id,
                frame_number: 0,
                surface_generation: 1,
                state: SurfaceAckState::Attached as u32,
                producer: gdi,
                renderer_pid: 11,
                active_tile: -1,
                status_code: 0,
            };
            assert_eq!(umeshu_host_session_handle_ack(session, &ack), 1);
            assert!(umeshu_host_session_begin_release(session, 0, release.as_mut_ptr()) < 0);
            assert_eq!(
                umeshu_host_session_begin_release(session, destroyed, release.as_mut_ptr()),
                1
            );
            assert_eq!(release.assume_init().surface_generation, 1);
            ack.state = SurfaceAckState::Released as u32;
            assert_eq!(umeshu_host_session_handle_ack(session, &ack), 1);
            assert_eq!(
                umeshu_host_session_begin_release(session, destroyed, release.as_mut_ptr()),
                0
            );
            assert_eq!(
                umeshu_host_session_begin_surface(
                    session,
                    100,
                    200,
                    gdi,
                    mode,
                    0,
                    delivered.as_mut_ptr()
                ),
                0
            );
            assert_eq!(umeshu_host_session_handle_ack(session, &ack), 2);
            assert_eq!(umeshu_host_session_current_generation(session), 2);
            assert!(umeshu_host_session_handle_ack(session, ptr::null()) < 0);
            assert_eq!(umeshu_host_session_current_generation(ptr::null()), 0);
            umeshu_host_session_free(session);
            umeshu_host_session_free(ptr::null_mut());
        }
    }
}
