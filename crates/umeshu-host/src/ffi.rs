//! 供 C 与 Android 原生调用方使用的宿主会话接口。

use crate::geometry::{ScalingMode, Size};
use crate::prefix_links::{self, LinkError};
use crate::prefix_ops;
use crate::prefix_store::{self, PrefixStore};
use crate::session::{AckDisposition, HostSession};
use crate::wine_registry;
use serde::Serialize;
use std::ffi::{CStr, CString, c_char};
use std::io;
use std::path::Path;
use umeshu_launch::{
    DeviceCaps, DisplayCaps, LaunchOverrides, LaunchPlan, RegistryEntry, StageMode,
};
use umeshu_profile::{ExecutableArch, GameFacts, GameSettings, ProfileError, Resolution};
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

/// 更新视口缩放模式（`0 = Fit`、`1 = Integer`、`2 = Stretch`、`3 = Fill`）。
/// Fill 模式的目标矩形可包含负坐标。
///
/// 返回值：
/// - `1`：模式已更新且向非空 `out_rect4` 写出有效目标矩形 `[x, y, 宽, 高]`；
/// - `0`：模式已更新，但未写出目标矩形（`out_rect4` 为空，或视图/内容尺寸尚未就绪）；
/// - `-1`：`session` 为空指针或 `mode` 不是有效的缩放模式值。
///
/// # Safety
/// 非空句柄须有效且由本次调用独占。非空输出须指向独立、对齐、可写的四个连续整数。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_session_set_scaling_mode(
    session: *mut UmeshuHostSession,
    mode: u32,
    out_rect4: *mut i32,
) -> i32 {
    // SAFETY: 调用方保证非空句柄有效且独占。
    let Some(session) = (unsafe { session.as_mut() }) else {
        return -1;
    };
    let Some(mode) = ScalingMode::from_raw(mode) else {
        return -1;
    };
    let Some(rect) = session.0.set_scaling_mode(mode) else {
        return 0;
    };
    if out_rect4.is_null() {
        return 0;
    }
    let (Ok(width), Ok(height)) = (i32::try_from(rect.width), i32::try_from(rect.height)) else {
        return 0;
    };
    // SAFETY: 已检查输出非空，调用方保证其可容纳完整的四元素数组且满足 i32 对齐。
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

fn into_c_string(text: &str) -> CString {
    if text.as_bytes().contains(&0) {
        CString::new(text.replace('\0', "\\u0000")).expect("NUL bytes escaped")
    } else {
        CString::new(text).expect("no interior NUL bytes")
    }
}

/// # Safety
/// 若 `ptr` 非空，须指向以 NUL 结尾的有效可读 C 字符串，生命周期覆盖返回的切片。
unsafe fn read_utf8_cstr<'a>(ptr: *const c_char) -> Option<&'a str> {
    if ptr.is_null() {
        return None;
    }
    // SAFETY: 已检查指针非空，调用方保证字符串以 NUL 结尾且在 `'a` 期间有效可读。
    unsafe { CStr::from_ptr(ptr) }.to_str().ok()
}

/// # Safety
/// 若 `ptr` 非空，须指向以 NUL 结尾的有效可读 C 字符串，生命周期覆盖返回的切片。
unsafe fn read_non_empty_utf8_cstr<'a>(ptr: *const c_char) -> Option<&'a str> {
    // SAFETY: 由调用方保证非空指针有效且以 NUL 结尾。
    unsafe { read_utf8_cstr(ptr) }.filter(|s| !s.is_empty())
}

// Session tokens cross JNI as numbers. Never dereference a Java-provided address.
fn receivers() -> &'static std::sync::Mutex<
    std::collections::HashMap<u64, crate::diagnostic_wire::DiagnosticReceiver>,
> {
    static REGISTRY: std::sync::OnceLock<
        std::sync::Mutex<
            std::collections::HashMap<u64, crate::diagnostic_wire::DiagnosticReceiver>,
        >,
    > = std::sync::OnceLock::new();
    REGISTRY.get_or_init(Default::default)
}

/// Start the private diagnostic receiver. Returns JSON with handle and socket,
/// or null on failure. Release strings with umeshu_host_free_string.
///
/// # Safety
/// `directory` must be null or a readable, NUL-terminated UTF-8 string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_diagnostics_open(directory: *const c_char) -> *mut c_char {
    static NEXT: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(1);
    // SAFETY: The caller guarantees a NUL-terminated string or null.
    let Some(directory) = (unsafe { read_non_empty_utf8_cstr(directory) }) else {
        return std::ptr::null_mut();
    };
    let Ok(receiver) = crate::diagnostic_wire::DiagnosticReceiver::bind(Path::new(directory))
    else {
        return std::ptr::null_mut();
    };
    let id = NEXT.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    let response = serde_json::json!({"handle":id,"socket":receiver.path()});
    receivers()
        .lock()
        .unwrap_or_else(|p| p.into_inner())
        .insert(id, receiver);
    into_c_string(&response.to_string()).into_raw()
}

/// Snapshot or finish a receiver. Handle zero classifies host-only events.
/// A finishing call always releases a valid handle, including for bad JSON.
///
/// # Safety
/// `context` must be null or a readable, NUL-terminated UTF-8 string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_diagnostics_read(
    handle: u64,
    context: *const c_char,
    finish: i32,
) -> *mut c_char {
    let wire = if handle == 0 {
        serde_json::Value::Null
    } else if finish != 0 {
        let receiver = receivers()
            .lock()
            .unwrap_or_else(|p| p.into_inner())
            .remove(&handle);
        let Some(receiver) = receiver else {
            return std::ptr::null_mut();
        };
        receiver.finish()
    } else {
        let handles = receivers().lock().unwrap_or_else(|p| p.into_inner());
        let Some(receiver) = handles.get(&handle) else {
            return std::ptr::null_mut();
        };
        receiver.snapshot()
    };
    // SAFETY: The caller guarantees a NUL-terminated string or null.
    let Some(context) =
        (unsafe { read_utf8_cstr(context) }).and_then(|s| serde_json::from_str(s).ok())
    else {
        return std::ptr::null_mut();
    };
    into_c_string(&crate::diagnostics::summarize(wire, &context).to_string()).into_raw()
}

/// # Safety
/// The caller supplies writable output storage.
unsafe fn write_launch_error(out_json: *mut *mut c_char, err: &umeshu_launch::LaunchError) {
    let payload = serde_json::json!({"error":err.to_string(),
        "diagnostics":crate::diagnostics::early_failure("plan","plan.invalid",err)});
    // SAFETY: The caller checked the output pointer and transfers ownership to C.
    unsafe { out_json.write(into_c_string(&payload.to_string()).into_raw()) };
}

#[derive(Serialize)]
struct OkEnvelope<'a, T: ?Sized> {
    ok: &'a T,
}

/// # Safety
/// `out_json` 须指向独立、对齐且可写的 `*mut c_char`。
unsafe fn write_plan_error(out_json: *mut *mut c_char, message: &str) {
    let payload = serde_json::json!({ "error": message }).to_string();
    // SAFETY: 调用方保证 `out_json` 有效可写，并负责用 `umeshu_host_free_string` 释放结果。
    unsafe { out_json.write(into_c_string(&payload).into_raw()) };
}

/// # Safety
/// `out_json` 须指向独立、对齐且可写的 `*mut c_char`。
unsafe fn write_json_ok<T: Serialize + ?Sized>(out_json: *mut *mut c_char, value: &T) -> i32 {
    match serde_json::to_string(&OkEnvelope { ok: value }) {
        Ok(json) => {
            // SAFETY: 调用方保证 `out_json` 有效可写，并负责用 `umeshu_host_free_string` 释放结果。
            unsafe { out_json.write(into_c_string(&json).into_raw()) };
            0
        }
        Err(err) => {
            // SAFETY: 调用方保证 `out_json` 有效可写。
            unsafe { write_plan_error(out_json, &format!("failed to serialize response: {err}")) };
            -3
        }
    }
}

/// # Safety
/// 若 `out_error` 非空，须指向独立、对齐且可写的 `*mut c_char`。
unsafe fn init_optional_out(out_error: *mut *mut c_char) {
    if !out_error.is_null() {
        // SAFETY: 已检查指针非空，调用方保证其有效可写。
        unsafe { out_error.write(std::ptr::null_mut()) };
    }
}

/// # Safety
/// 若 `out_error` 非空，须指向独立、对齐且可写的 `*mut c_char`。
unsafe fn write_optional_error(out_error: *mut *mut c_char, message: &str) {
    if !out_error.is_null() {
        // SAFETY: 已检查指针非空，调用方保证其有效可写并负责释放结果。
        unsafe { out_error.write(into_c_string(message).into_raw()) };
    }
}

/// 扫描游戏目录并输出 `GameFacts` v1 UTF-8 JSON。
///
/// 返回值：
/// - `0`：成功，将堆分配的 UTF-8 JSON 指针写入 `*out_json`（由 [`umeshu_host_free_string`] 释放）；
/// - `-1`：参数无效（空指针、非 UTF-8 或空路径）；
/// - `-2`：目录内未找到任何 Windows 可执行文件；
/// - `-3`：I/O、序列化或其他错误。
///
/// 任何失败路径均在 `out_json` 非空时将 `*out_json` 置空。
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
    // SAFETY: 调用方保证非空路径有效且以 NUL 结尾。
    let Some(dir) = (unsafe { read_utf8_cstr(game_dir) }) else {
        return -1;
    };
    if dir.is_empty() {
        return -1;
    }
    match umeshu_profile::detect_facts(Path::new(dir)) {
        Ok(facts) => match serde_json::to_string(&facts) {
            Ok(json) => {
                // SAFETY: 输出指针有效，调用方取得字符串所有权。
                unsafe { out_json.write(into_c_string(&json).into_raw()) };
                0
            }
            Err(_) => -3,
        },
        Err(ProfileError::NoExecutableFound) => -2,
        Err(_) => -3,
    }
}

/// 迁移旧版 `LaunchProfile` JSON（或解析 v1 组合配置 JSON）为 `MigratedProfile` UTF-8 JSON。
///
/// 返回值：
/// - `0`：成功，将堆分配的 UTF-8 JSON 指针写入 `*out_json`（由 [`umeshu_host_free_string`] 释放）；
/// - `-1`：参数无效（空指针或非 UTF-8 字符串）；
/// - `-2`：不支持的 `schema_version`；
/// - `-3`：JSON 解析、迁移或序列化错误。
///
/// 失败时若 `out_json` 非空则将其置为 `NULL`。
///
/// # Safety
/// 非空 `legacy_json` 须指向以 NUL 结尾的可读字符串，非空 `out_json` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_profile_migrate_legacy_json(
    legacy_json: *const c_char,
    out_json: *mut *mut c_char,
) -> i32 {
    if out_json.is_null() {
        return -1;
    }
    // SAFETY: 输出可写，初始值可以未初始化。
    unsafe { out_json.write(std::ptr::null_mut()) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(raw) = (unsafe { read_utf8_cstr(legacy_json) }) else {
        return -1;
    };
    match umeshu_profile::migrate_legacy_profile_json(raw) {
        Ok(migrated) => match serde_json::to_string(&migrated) {
            Ok(json) => {
                // SAFETY: 输出指针有效，调用方取得字符串所有权。
                unsafe { out_json.write(into_c_string(&json).into_raw()) };
                0
            }
            Err(_) => -3,
        },
        Err(ProfileError::UnsupportedSchemaVersion(_)) => -2,
        Err(_) => -3,
    }
}

/// 解析 `GameFacts`、`GameSettings` 与 `DeviceCaps` JSON 并计算启动方案。
///
/// 当 `out_json` 非空时，无论成功或失败均写出由 [`umeshu_host_free_string`] 释放的 UTF-8 JSON：
/// - 返回 `0`：`{"ok": <LaunchPlan>}`；
/// - 返回 `-1`：参数为空或非法 UTF-8，写出 `{"error": "<message>"}`（`out_json` 为空时直接返回 `-1`）；
/// - 返回 `-2`：JSON 反序列化失败，写出 `{"error": "<message>"}`；
/// - 返回 `-3`：启动方案规划或校验失败，写出 `{"error": "<message>"}`。
///
/// # Safety
/// 非空输入指针须分别指向以 NUL 结尾的可读字符串；非空 `out_json` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_launch_plan_json(
    facts_json: *const c_char,
    settings_json: *const c_char,
    caps_json: *const c_char,
    out_json: *mut *mut c_char,
) -> i32 {
    // SAFETY: Both functions share the same pointer contract and null means no overrides.
    unsafe {
        umeshu_launch_plan_with_overrides_json(
            facts_json,
            settings_json,
            std::ptr::null(),
            caps_json,
            out_json,
        )
    }
}

/// 规划前合并覆盖项。空指针或空字符串表示采用原始设置。
/// 返回码、JSON 格式和所有权约定与 [umeshu_launch_plan_json] 相同。
///
/// # Safety
/// 非空输入指针须指向以 NUL 结尾的可读字符串。非空输出指针须指向独立且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_launch_plan_with_overrides_json(
    facts_json: *const c_char,
    settings_json: *const c_char,
    overrides_json: *const c_char,
    caps_json: *const c_char,
    out_json: *mut *mut c_char,
) -> i32 {
    if out_json.is_null() {
        return -1;
    }
    // SAFETY: 输出可写，先置空以防异常路径留下未初始化值。
    unsafe { out_json.write(std::ptr::null_mut()) };

    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(facts_str) = (unsafe { read_utf8_cstr(facts_json) }) else {
        // SAFETY: `out_json` 已判空，调用方保证其有效可写。
        unsafe { write_plan_error(out_json, "facts_json must be non-null valid UTF-8") };
        return -1;
    };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(settings_str) = (unsafe { read_utf8_cstr(settings_json) }) else {
        // SAFETY: `out_json` 已判空，调用方保证其有效可写。
        unsafe { write_plan_error(out_json, "settings_json must be non-null valid UTF-8") };
        return -1;
    };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(caps_str) = (unsafe { read_utf8_cstr(caps_json) }) else {
        // SAFETY: `out_json` 已判空，调用方保证其有效可写。
        unsafe { write_plan_error(out_json, "caps_json must be non-null valid UTF-8") };
        return -1;
    };

    // SAFETY: The caller provides a readable NUL-terminated string for each non-null input.
    let overrides_str = match unsafe { read_utf8_cstr(overrides_json) } {
        None if overrides_json.is_null() => None,
        Some("") => None,
        Some(text) => Some(text),
        None => {
            // SAFETY: The output pointer was checked and is writable by contract.
            unsafe { write_plan_error(out_json, "overrides_json must be valid UTF-8") };
            return -1;
        }
    };

    let facts: GameFacts = match serde_json::from_str(facts_str) {
        Ok(v) => v,
        Err(err) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_plan_error(out_json, &format!("invalid facts_json: {err}")) };
            return -2;
        }
    };
    let settings: GameSettings = match serde_json::from_str(settings_str) {
        Ok(v) => v,
        Err(err) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_plan_error(out_json, &format!("invalid settings_json: {err}")) };
            return -2;
        }
    };
    let caps: DeviceCaps = match serde_json::from_str(caps_str) {
        Ok(v) => v,
        Err(err) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_plan_error(out_json, &format!("invalid caps_json: {err}")) };
            return -2;
        }
    };

    let overrides = match overrides_str
        .map(serde_json::from_str::<LaunchOverrides>)
        .transpose()
    {
        Ok(value) => value,
        Err(err) => {
            // SAFETY: The output pointer was checked and is writable by contract.
            unsafe { write_plan_error(out_json, &format!("invalid overrides_json: {err}")) };
            return -2;
        }
    };

    match umeshu_launch::plan_with_overrides(&facts, &settings, overrides.as_ref(), &caps) {
        Ok(plan) => match serde_json::to_string(&serde_json::json!({ "ok": plan })) {
            Ok(json) => {
                // SAFETY: `out_json` 已判空，调用方取得字符串所有权。
                unsafe { out_json.write(into_c_string(&json).into_raw()) };
                0
            }
            Err(err) => {
                // SAFETY: `out_json` 已判空，调用方保证其有效可写。
                unsafe { write_plan_error(out_json, &format!("failed to serialize plan: {err}")) };
                -3
            }
        },
        Err(err) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_launch_error(out_json, &err) };
            -3
        }
    }
}

/// 解析并校验 `LaunchPlan` JSON。
///
/// 返回值：
/// - `0`：校验通过，若 `out_error` 非空则写入 `NULL`；
/// - `-1`：`plan_json` 为空或非 UTF-8；
/// - `-2`：`plan_json` JSON 反序列化失败；
/// - `-3`：`LaunchPlan` 校验失败。
///
/// 失败且 `out_error` 非空时，写出由 [`umeshu_host_free_string`] 释放的 UTF-8 错误描述。
///
/// # Safety
/// 非空 `plan_json` 须指向以 NUL 结尾的可读字符串；非空 `out_error` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_launch_validate_plan_json(
    plan_json: *const c_char,
    out_error: *mut *mut c_char,
) -> i32 {
    if !out_error.is_null() {
        // SAFETY: 已检查指针非空，调用方保证其可写。
        unsafe { out_error.write(std::ptr::null_mut()) };
    }
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(raw) = (unsafe { read_utf8_cstr(plan_json) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "plan_json must be non-null valid UTF-8") };
        return -1;
    };
    let plan: LaunchPlan = match serde_json::from_str(raw) {
        Ok(v) => v,
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &format!("invalid plan_json: {err}")) };
            return -2;
        }
    };
    match umeshu_launch::validate_plan(&plan) {
        Ok(()) => 0,
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &err.to_string()) };
            -3
        }
    }
}

/// 将 `LaunchOverrides` JSON 合并到 `LaunchPlan` JSON 并校验结果。
///
/// 当 `out_json` 非空时，无论成功或失败均写出由 [`umeshu_host_free_string`] 释放的 UTF-8 JSON：
/// - 返回 `0`：`{"ok": <LaunchPlan>}`；
/// - 返回 `-1`：参数为空或非法 UTF-8，写出 `{"error": "<message>"}`（`out_json` 为空时直接返回 `-1`）；
/// - 返回 `-2`：JSON 反序列化失败，写出 `{"error": "<message>"}`；
/// - 返回 `-3`：覆盖合并、校验或序列化失败，写出 `{"error": "<message>"}`。
///
/// # Safety
/// 非空输入指针须分别指向以 NUL 结尾的可读字符串；非空 `out_json` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_launch_apply_overrides_json(
    plan_json: *const c_char,
    overrides_json: *const c_char,
    out_json: *mut *mut c_char,
) -> i32 {
    if out_json.is_null() {
        return -1;
    }
    // SAFETY: 输出可写，先置空以防异常路径留下未初始化值。
    unsafe { out_json.write(std::ptr::null_mut()) };

    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(plan_str) = (unsafe { read_utf8_cstr(plan_json) }) else {
        // SAFETY: `out_json` 已判空，调用方保证其有效可写。
        unsafe { write_plan_error(out_json, "plan_json must be non-null valid UTF-8") };
        return -1;
    };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(overrides_str) = (unsafe { read_utf8_cstr(overrides_json) }) else {
        // SAFETY: `out_json` 已判空，调用方保证其有效可写。
        unsafe { write_plan_error(out_json, "overrides_json must be non-null valid UTF-8") };
        return -1;
    };

    let plan: LaunchPlan = match serde_json::from_str(plan_str) {
        Ok(v) => v,
        Err(err) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_plan_error(out_json, &format!("invalid plan_json: {err}")) };
            return -2;
        }
    };
    let overrides: LaunchOverrides = match serde_json::from_str(overrides_str) {
        Ok(v) => v,
        Err(err) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_plan_error(out_json, &format!("invalid overrides_json: {err}")) };
            return -2;
        }
    };

    match umeshu_launch::apply_overrides(plan, &overrides) {
        Ok(merged) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_json_ok(out_json, &merged) }
        }
        Err(err) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_launch_error(out_json, &err) };
            -3
        }
    }
}

/// 将静态设置表单模式清单（`SettingsSchema`）序列化为 UTF-8 JSON。
///
/// 成功返回 `0` 并将结果写入 `*out_json`（由 [`umeshu_host_free_string`] 释放）；
/// `out_json` 为空或序列化失败时返回 `-1`。
///
/// # Safety
/// 非空 `out_json` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_launch_settings_schema_json(out_json: *mut *mut c_char) -> i32 {
    if out_json.is_null() {
        return -1;
    }
    // SAFETY: 输出可写，初始值可以未初始化。
    unsafe { out_json.write(std::ptr::null_mut()) };
    match serde_json::to_string(&umeshu_launch::settings_schema()) {
        Ok(json) => {
            // SAFETY: 输出指针有效，调用方取得字符串所有权。
            unsafe { out_json.write(into_c_string(&json).into_raw()) };
            0
        }
        Err(_) => -1,
    }
}

/// 按 [`umeshu_launch::resolve_display_plan`] 规则解析虚拟桌面像素尺寸与最大刷新率。
///
/// - `screen_width_px`、`screen_height_px`、`screen_refresh_mhz` 为 `0` 时按无显示器默认值处理；
/// - `virtual_width` 与 `virtual_height` 均为 `0` 表示自动推导，均大于 `0` 表示显式虚拟桌面；
/// - 仅一侧为 `0` 或任一输出指针为空时返回 `-1`；成功写出三个输出并返回 `0`。
///
/// # Safety
/// 三个非空输出指针须分别指向独立、对齐且可写的 `u32` 空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_launch_resolve_display_plan(
    screen_width_px: u32,
    screen_height_px: u32,
    screen_refresh_mhz: u32,
    virtual_width: u32,
    virtual_height: u32,
    out_virtual_width: *mut u32,
    out_virtual_height: *mut u32,
    out_max_refresh_mhz: *mut u32,
) -> i32 {
    if out_virtual_width.is_null()
        || out_virtual_height.is_null()
        || out_max_refresh_mhz.is_null()
        || (virtual_width == 0) != (virtual_height == 0)
    {
        return -1;
    }
    let settings = GameSettings {
        virtual_desktop: (virtual_width > 0).then_some(Resolution {
            width: virtual_width,
            height: virtual_height,
        }),
        ..GameSettings::default()
    };
    let caps = DeviceCaps {
        display: DisplayCaps {
            width_px: screen_width_px,
            height_px: screen_height_px,
            refresh_mhz: screen_refresh_mhz,
            density_dpi: 0,
        },
        ..DeviceCaps::default()
    };
    let resolved = umeshu_launch::resolve_display_plan(&settings, &caps);
    // SAFETY: 已检查三个输出指针均非空，调用方保证其独立、对齐且可写。
    unsafe {
        out_virtual_width.write(resolved.virtual_width);
        out_virtual_height.write(resolved.virtual_height);
        out_max_refresh_mhz.write(resolved.max_refresh_mhz);
    }
    0
}

/// 把 prefix 中与 `wine_dll_dir` 下 `*-windows` 模块逐字节相同的副本替换为指向共享模块的
/// 符号链接，并删除指向已不存在模块的旧链接。仅当 `wineserver` 带有写时复制保护时执行。
///
/// 当 `out_json` 非空时总是写出由 [`umeshu_host_free_string`] 释放的 UTF-8 JSON：
/// - 返回 `0`：`{"linked", "already_linked", "removed", "bytes_saved"}`；
/// - 返回 `-1`：参数为空或非法 UTF-8，写出 `{"error"}`（`out_json` 为空时直接返回 `-1`）；
/// - 返回 `-2`：wineserver 不带保护，prefix 未修改，写出 `{"error"}`；
/// - 返回 `-3`：读写失败，已替换的链接保持有效，写出 `{"error"}`。
///
/// # Safety
/// 非空输入指针须分别指向以 NUL 结尾的可读字符串；非空 `out_json` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_link_prefix_modules(
    prefix: *const c_char,
    wine_dll_dir: *const c_char,
    wineserver: *const c_char,
    out_json: *mut *mut c_char,
) -> i32 {
    if out_json.is_null() {
        return -1;
    }
    // SAFETY: 输出可写，先置空以防异常路径留下未初始化值。
    unsafe { out_json.write(std::ptr::null_mut()) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let args = unsafe {
        (
            read_utf8_cstr(prefix),
            read_utf8_cstr(wine_dll_dir),
            read_utf8_cstr(wineserver),
        )
    };
    let (Some(prefix), Some(dll_dir), Some(server)) = args else {
        // SAFETY: `out_json` 已判空，调用方保证其有效可写。
        unsafe { write_plan_error(out_json, "paths must be non-null valid UTF-8") };
        return -1;
    };
    match prefix_links::link_prefix_modules(
        Path::new(prefix),
        Path::new(dll_dir),
        Path::new(server),
    ) {
        Ok(report) => {
            // SAFETY: 输出指针有效，调用方取得字符串所有权。
            unsafe { out_json.write(into_c_string(&report.to_json()).into_raw()) };
            0
        }
        Err(err) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_plan_error(out_json, &err.to_string()) };
            match err {
                LinkError::Unsupported => -2,
                LinkError::Io(_) => -3,
            }
        }
    }
}

/// 将 `Vec<RegistryEntry>` JSON 离线写入 prefix 下的 `system.reg`、`user.reg` 和 `userdef.reg`。
///
/// 返回值：
/// - `0`：成功，若 `out_error` 非空则写入 `NULL`；
/// - `-1`：参数为空、空路径或非法 UTF-8；
/// - `-2`：`entries_json` JSON 反序列化失败；
/// - `-3`：注册表文件读写失败。
///
/// 失败且 `out_error` 非空时，写出由 [`umeshu_host_free_string`] 释放的 UTF-8 错误描述。
///
/// # Safety
/// 非空输入指针须分别指向以 NUL 结尾的可读字符串；非空 `out_error` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_patch_registry_json(
    prefix: *const c_char,
    entries_json: *const c_char,
    out_error: *mut *mut c_char,
) -> i32 {
    // SAFETY: `out_error` 非空时由调用方保证有效可写。
    unsafe { init_optional_out(out_error) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(prefix_str) = (unsafe { read_non_empty_utf8_cstr(prefix) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "prefix must be non-null non-empty UTF-8") };
        return -1;
    };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(entries_str) = (unsafe { read_utf8_cstr(entries_json) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "entries_json must be non-null valid UTF-8") };
        return -1;
    };
    let entries: Vec<RegistryEntry> = match serde_json::from_str(entries_str) {
        Ok(v) => v,
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &format!("invalid entries_json: {err}")) };
            return -2;
        }
    };
    match wine_registry::apply_entries(Path::new(prefix_str), &entries) {
        Ok(()) => 0,
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &err.to_string()) };
            -3
        }
    }
}

/// 在 `system.reg` 中禁用不需要的桌面后台服务，并移除 `winemenubuilder` 启动项。
///
/// 返回值：
/// - `0`：成功，若 `out_error` 非空则写入 `NULL`；
/// - `-1`：参数为空、空路径或非法 UTF-8；
/// - `-3`：注册表文件读写失败。
///
/// 失败且 `out_error` 非空时，写出由 [`umeshu_host_free_string`] 释放的 UTF-8 错误描述。
///
/// # Safety
/// 非空 `prefix` 须指向以 NUL 结尾的可读字符串；非空 `out_error` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_prune_desktop_services(
    prefix: *const c_char,
    out_error: *mut *mut c_char,
) -> i32 {
    // SAFETY: `out_error` 非空时由调用方保证有效可写。
    unsafe { init_optional_out(out_error) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(prefix_str) = (unsafe { read_non_empty_utf8_cstr(prefix) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "prefix must be non-null non-empty UTF-8") };
        return -1;
    };
    match wine_registry::prune_desktop_services(Path::new(prefix_str)) {
        Ok(()) => 0,
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &err.to_string()) };
            -3
        }
    }
}

/// 使用 [`prefix_store::safe_prefix_id`] 净化 `prefix_id` 并解析其在 `prefix_root` 下的目录路径。
///
/// 当 `out_json` 非空时总是写出由 [`umeshu_host_free_string`] 释放的 UTF-8 JSON：
/// - 返回 `0`：`{"ok": "<path>"}`；
/// - 返回 `-1`：参数无效，写出 `{"error": "<message>"}`（`out_json` 为空时直接返回 `-1`）；
/// - 返回 `-3`：路径校验、I/O 或序列化失败，写出 `{"error": "<message>"}`。
///
/// # Safety
/// 非空输入指针须分别指向以 NUL 结尾的可读字符串；非空 `out_json` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_prefix_resolve_dir_json(
    prefix_root: *const c_char,
    prefix_id: *const c_char,
    out_json: *mut *mut c_char,
) -> i32 {
    if out_json.is_null() {
        return -1;
    }
    // SAFETY: 输出可写，先置空以防异常路径留下未初始化值。
    unsafe { out_json.write(std::ptr::null_mut()) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(root) = (unsafe { read_non_empty_utf8_cstr(prefix_root) }) else {
        // SAFETY: `out_json` 已判空，调用方保证其有效可写。
        unsafe { write_plan_error(out_json, "prefix_root must be non-null non-empty UTF-8") };
        return -1;
    };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(id) = (unsafe { read_utf8_cstr(prefix_id) }) else {
        // SAFETY: `out_json` 已判空，调用方保证其有效可写。
        unsafe { write_plan_error(out_json, "prefix_id must be non-null valid UTF-8") };
        return -1;
    };
    let store = match PrefixStore::new(Path::new(root)) {
        Ok(s) => s,
        Err(err) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_plan_error(out_json, &err.to_string()) };
            return -3;
        }
    };
    match store.prefix_dir_sanitized(id) {
        Ok(dir) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_json_ok(out_json, &dir) }
        }
        Err(err) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_plan_error(out_json, &err.to_string()) };
            -3
        }
    }
}

/// 列出 `prefix_root` 下所有名称满足 `safe_prefix_id(id) == id` 的 prefix 元数据。
///
/// 当 `out_json` 非空时总是写出由 [`umeshu_host_free_string`] 释放的 UTF-8 JSON：
/// - 返回 `0`：`{"ok": [<PrefixInfo>...]}`；
/// - 返回 `-1`：参数无效，写出 `{"error": "<message>"}`（`out_json` 为空时直接返回 `-1`）；
/// - 返回 `-3`：I/O 或序列化失败，写出 `{"error": "<message>"}`。
///
/// # Safety
/// 非空 `prefix_root` 须指向以 NUL 结尾的可读字符串；非空 `out_json` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_prefix_list_json(
    prefix_root: *const c_char,
    out_json: *mut *mut c_char,
) -> i32 {
    if out_json.is_null() {
        return -1;
    }
    // SAFETY: 输出可写，先置空以防异常路径留下未初始化值。
    unsafe { out_json.write(std::ptr::null_mut()) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(root) = (unsafe { read_non_empty_utf8_cstr(prefix_root) }) else {
        // SAFETY: `out_json` 已判空，调用方保证其有效可写。
        unsafe { write_plan_error(out_json, "prefix_root must be non-null non-empty UTF-8") };
        return -1;
    };
    let store = match PrefixStore::new(Path::new(root)) {
        Ok(s) => s,
        Err(err) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_plan_error(out_json, &err.to_string()) };
            return -3;
        }
    };
    match store.list_prefixes() {
        Ok(mut prefixes) => {
            prefixes.retain(|info| prefix_store::safe_prefix_id(&info.prefix_id) == info.prefix_id);
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_json_ok(out_json, &prefixes) }
        }
        Err(err) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_plan_error(out_json, &err.to_string()) };
            -3
        }
    }
}

/// 使用 [`prefix_store::safe_prefix_id`] 查询单个 prefix 的元数据（不存在时返回 `null`）。
///
/// 当 `out_json` 非空时总是写出由 [`umeshu_host_free_string`] 释放的 UTF-8 JSON：
/// - 返回 `0`：`{"ok": <PrefixInfo | null>}`；
/// - 返回 `-1`：参数无效，写出 `{"error": "<message>"}`（`out_json` 为空时直接返回 `-1`）；
/// - 返回 `-3`：I/O 或序列化失败，写出 `{"error": "<message>"}`。
///
/// # Safety
/// 非空输入指针须分别指向以 NUL 结尾的可读字符串；非空 `out_json` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_prefix_get_json(
    prefix_root: *const c_char,
    prefix_id: *const c_char,
    out_json: *mut *mut c_char,
) -> i32 {
    if out_json.is_null() {
        return -1;
    }
    // SAFETY: 输出可写，先置空以防异常路径留下未初始化值。
    unsafe { out_json.write(std::ptr::null_mut()) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(root) = (unsafe { read_non_empty_utf8_cstr(prefix_root) }) else {
        // SAFETY: `out_json` 已判空，调用方保证其有效可写。
        unsafe { write_plan_error(out_json, "prefix_root must be non-null non-empty UTF-8") };
        return -1;
    };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(id) = (unsafe { read_utf8_cstr(prefix_id) }) else {
        // SAFETY: `out_json` 已判空，调用方保证其有效可写。
        unsafe { write_plan_error(out_json, "prefix_id must be non-null valid UTF-8") };
        return -1;
    };
    let store = match PrefixStore::new(Path::new(root)) {
        Ok(s) => s,
        Err(err) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_plan_error(out_json, &err.to_string()) };
            return -3;
        }
    };
    let safe_id = prefix_store::safe_prefix_id(id);
    match store.get_prefix_opt(&safe_id) {
        Ok(info) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_json_ok(out_json, &info) }
        }
        Err(err) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_plan_error(out_json, &err.to_string()) };
            -3
        }
    }
}

/// 使用 [`prefix_store::safe_prefix_id`] 加锁并删除未使用的 prefix 目录树（不跟随符号链接）。
///
/// 返回值：
/// - `0`：成功，若 `out_error` 非空则写入 `NULL`；
/// - `-1`：参数无效；
/// - `-3`：I/O 或锁冲突失败。
///
/// # Safety
/// 非空输入指针须分别指向以 NUL 结尾的可读字符串；非空 `out_error` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_prefix_delete(
    prefix_root: *const c_char,
    prefix_id: *const c_char,
    out_error: *mut *mut c_char,
) -> i32 {
    // SAFETY: `out_error` 非空时由调用方保证有效可写。
    unsafe { init_optional_out(out_error) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(root) = (unsafe { read_non_empty_utf8_cstr(prefix_root) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "prefix_root must be non-null non-empty UTF-8") };
        return -1;
    };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(id) = (unsafe { read_utf8_cstr(prefix_id) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "prefix_id must be non-null valid UTF-8") };
        return -1;
    };
    let store = match PrefixStore::new(Path::new(root)) {
        Ok(s) => s,
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &err.to_string()) };
            return -3;
        }
    };
    let safe_id = prefix_store::safe_prefix_id(id);
    match store.delete_prefix(&safe_id) {
        Ok(()) => 0,
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &err.to_string()) };
            -3
        }
    }
}

/// 使用 [`prefix_store::safe_prefix_id`] 加锁并清空指定 prefix 目录以便下次启动重新初始化。
///
/// 返回值：
/// - `0`：成功，若 `out_error` 非空则写入 `NULL`；
/// - `-1`：参数无效；
/// - `-3`：I/O 或锁冲突失败。
///
/// # Safety
/// 非空输入指针须分别指向以 NUL 结尾的可读字符串；非空 `out_error` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_prefix_reset(
    prefix_root: *const c_char,
    prefix_id: *const c_char,
    out_error: *mut *mut c_char,
) -> i32 {
    // SAFETY: `out_error` 非空时由调用方保证有效可写。
    unsafe { init_optional_out(out_error) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(root) = (unsafe { read_non_empty_utf8_cstr(prefix_root) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "prefix_root must be non-null non-empty UTF-8") };
        return -1;
    };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(id) = (unsafe { read_utf8_cstr(prefix_id) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "prefix_id must be non-null valid UTF-8") };
        return -1;
    };
    let store = match PrefixStore::new(Path::new(root)) {
        Ok(s) => s,
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &err.to_string()) };
            return -3;
        }
    };
    let safe_id = prefix_store::safe_prefix_id(id);
    match store.reset_prefix(&safe_id) {
        Ok(_) => 0,
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &err.to_string()) };
            -3
        }
    }
}

/// 使用 [`prefix_store::safe_prefix_id`] 扫描指定 prefix 下 `drive_c/users` 中的存档目录路径列表。
///
/// 当 `out_json` 非空时总是写出由 [`umeshu_host_free_string`] 释放的 UTF-8 JSON：
/// - 返回 `0`：`{"ok": ["<path>", ...]}`（prefix 或用户目录不存在时为空数组）；
/// - 返回 `-1`：参数无效，写出 `{"error": "<message>"}`（`out_json` 为空时直接返回 `-1`）；
/// - 返回 `-3`：I/O 或序列化失败，写出 `{"error": "<message>"}`。
///
/// # Safety
/// 非空输入指针须分别指向以 NUL 结尾的可读字符串；非空 `out_json` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_prefix_discover_saves_json(
    prefix_root: *const c_char,
    prefix_id: *const c_char,
    out_json: *mut *mut c_char,
) -> i32 {
    // SAFETY: Forward the same C string and output guarantees.
    unsafe { discover_saves_json(prefix_root, prefix_id, None, out_json) }
}

/// Include game-local save folders in the prefix save directory JSON array.
///
/// # Safety
/// Inputs must be readable NUL-terminated strings and the output writable and independent.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_prefix_discover_saves_with_game_json(
    prefix_root: *const c_char,
    prefix_id: *const c_char,
    game_dir: *const c_char,
    out_json: *mut *mut c_char,
) -> i32 {
    // SAFETY: Forward the same C string and output guarantees.
    unsafe { discover_saves_json(prefix_root, prefix_id, Some(game_dir), out_json) }
}

unsafe fn discover_saves_json(
    prefix_root: *const c_char,
    prefix_id: *const c_char,
    game_dir: Option<*const c_char>,
    out_json: *mut *mut c_char,
) -> i32 {
    if out_json.is_null() {
        return -1;
    }
    // SAFETY: 输出可写，先置空以防异常路径留下未初始化值。
    unsafe { out_json.write(std::ptr::null_mut()) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(root) = (unsafe { read_non_empty_utf8_cstr(prefix_root) }) else {
        // SAFETY: `out_json` 已判空，调用方保证其有效可写。
        unsafe { write_plan_error(out_json, "prefix_root must be non-null non-empty UTF-8") };
        return -1;
    };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(id) = (unsafe { read_utf8_cstr(prefix_id) }) else {
        // SAFETY: `out_json` 已判空，调用方保证其有效可写。
        unsafe { write_plan_error(out_json, "prefix_id must be non-null valid UTF-8") };
        return -1;
    };
    let store = match PrefixStore::new(Path::new(root)) {
        Ok(s) => s,
        Err(err) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_plan_error(out_json, &err.to_string()) };
            return -3;
        }
    };
    let safe_id = prefix_store::safe_prefix_id(id);
    let result = if let Some(game) = game_dir {
        // SAFETY: The caller supplies a readable string or null.
        let Some(game) = (unsafe { read_non_empty_utf8_cstr(game) }) else {
            // SAFETY: The output is non-null and writable.
            unsafe { write_plan_error(out_json, "game_dir must be non-empty UTF-8") };
            return -1;
        };
        store
            .prefix_dir(&safe_id)
            .and_then(|dir| prefix_store::discover_save_dirs_with_game_dir(&dir, Path::new(game)))
    } else {
        store.discover_save_dirs(&safe_id)
    };
    match result {
        Ok(saves) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_json_ok(out_json, &saves) }
        }
        Err(err) => {
            // SAFETY: `out_json` 已判空，调用方保证其有效可写。
            unsafe { write_plan_error(out_json, &err.to_string()) };
            -3
        }
    }
}

/// Mount an ISO as managed D: under a temporary exclusive prefix lock.
/// The prefix's wineserver must be offline.
///
/// # Safety
/// Non-null inputs must be NUL-terminated. The output must be independent and writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_mount_disc_image_json(
    prefix: *const c_char,
    source: *const c_char,
    out_json: *mut *mut c_char,
) -> i32 {
    if out_json.is_null() {
        return -1;
    }
    // SAFETY: Inputs are readable C strings or null by contract.
    let args = unsafe { read_non_empty_utf8_cstr(prefix).zip(read_non_empty_utf8_cstr(source)) };
    let Some((prefix, source)) = args else {
        // SAFETY: Output is non-null and writable.
        unsafe { write_plan_error(out_json, "prefix and source must be non-empty UTF-8") };
        return -1;
    };
    let prefix = Path::new(prefix);
    let result = std::panic::catch_unwind(|| {
        let _lock = prefix_store::lock_prefix(prefix)?;
        crate::disc_image::mount_iso(prefix, Path::new(source))
    })
    .unwrap_or_else(|_| Err(io::Error::other("disc mount failed")));
    match result {
        // SAFETY: Output is non-null and writable.
        Ok(()) => unsafe { write_json_ok(out_json, "D:") },
        Err(err) => {
            // SAFETY: Output is non-null and writable.
            unsafe { write_plan_error(out_json, &err.to_string()) };
            -3
        }
    }
}

/// Remove the managed disc while the prefix's wineserver is offline.
///
/// # Safety
/// A non-null input must be NUL-terminated. Any output must be independent and writable.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_unmount_prefix_discs(
    prefix: *const c_char,
    out_error: *mut *mut c_char,
) -> i32 {
    // SAFETY: Optional output is writable and prefix is a readable string or null.
    let Some(prefix) = (unsafe {
        init_optional_out(out_error);
        read_non_empty_utf8_cstr(prefix)
    }) else {
        // SAFETY: The optional output is writable.
        unsafe { write_optional_error(out_error, "prefix must be non-empty UTF-8") };
        return -1;
    };
    let prefix = Path::new(prefix);
    let result = std::panic::catch_unwind(|| {
        let _lock = prefix_store::lock_prefix(prefix)?;
        crate::disc_image::unmount_managed_iso(prefix)
    })
    .unwrap_or_else(|_| Err(io::Error::other("disc unmount failed")));
    match result {
        Ok(_) => 0,
        Err(err) => {
            // SAFETY: The optional output is writable.
            unsafe { write_optional_error(out_error, &err.to_string()) };
            -3
        }
    }
}

/// Validate Wine hive headers. Supply "android" or "macos" for a bundled
/// template to also verify the target platform and schema. Returns 1 or 0.
///
/// # Safety
/// Non-null inputs must be readable NUL-terminated UTF-8 strings.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_prefix_valid_template(
    directory: *const c_char,
    platform: *const c_char,
) -> i32 {
    // SAFETY: The caller guarantees both non-null strings remain readable.
    let (dir, target) = unsafe {
        (
            read_non_empty_utf8_cstr(directory),
            read_non_empty_utf8_cstr(platform),
        )
    };
    let Some(dir) = dir else { return 0 };
    if !platform.is_null() && !matches!(target, Some("android" | "macos")) {
        return 0;
    }
    i32::from(
        std::panic::catch_unwind(|| prefix_ops::valid_template(Path::new(dir), target))
            .unwrap_or(false),
    )
}

/// Populate a Wine prefix. Null template means update runtime files only.
/// Module links require wineserver's COW marker and WINE_DLL_DIR at launch.
/// Returns 0 on success, -1 for invalid strings, -3 for filesystem errors.
///
/// # Safety
/// Non-null input pointers must refer to readable NUL-terminated UTF-8 strings.
/// A non-null output must be writable and independent of the input buffers.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_prefix_install_runtime(
    template_dir: *const c_char,
    prefix: *const c_char,
    wine_dir: *const c_char,
    wineserver: *const c_char,
    out_error: *mut *mut c_char,
) -> i32 {
    // SAFETY: The caller guarantees valid strings and an independent writable output.
    let (template, prefix, wine, server) = unsafe {
        init_optional_out(out_error);
        (
            read_non_empty_utf8_cstr(template_dir),
            read_non_empty_utf8_cstr(prefix),
            read_non_empty_utf8_cstr(wine_dir),
            read_non_empty_utf8_cstr(wineserver),
        )
    };
    let (Some(dst), Some(root), Some(server), true) = (
        prefix,
        wine,
        server,
        template_dir.is_null() || template.is_some(),
    ) else {
        // SAFETY: Output is writable if non-null.
        unsafe { write_optional_error(out_error, "invalid prefix installation paths") };
        return -1;
    };
    let result = std::panic::catch_unwind(|| {
        prefix_ops::install_prefix_runtime(
            template.map(Path::new),
            Path::new(dst),
            Path::new(root),
            Some(Path::new(server)),
        )
    })
    .unwrap_or_else(|_| Err(io::Error::other("prefix installation failed")));
    if let Err(error) = result {
        // SAFETY: Output is writable if non-null.
        unsafe { write_optional_error(out_error, &error.to_string()) };
        return -3;
    }
    0
}

/// 从模板目录克隆 Wine prefix，补齐标准目录与 `dosdevices` 链接、同步 Wine 运行时链接、
/// 复制基础注册表并禁用 Wine 自动更新。
///
/// 返回值：
/// - `0`：成功，若 `out_error` 非空则写入 `NULL`；
/// - `-1`：参数无效；
/// - `-3`：I/O 失败。
///
/// # Safety
/// 非空输入指针须分别指向以 NUL 结尾的可读字符串；非空 `out_error` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_prefix_clone_template(
    template_dir: *const c_char,
    prefix: *const c_char,
    wine_dir: *const c_char,
    out_error: *mut *mut c_char,
) -> i32 {
    // SAFETY: `out_error` 非空时由调用方保证有效可写。
    unsafe { init_optional_out(out_error) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(tpl) = (unsafe { read_non_empty_utf8_cstr(template_dir) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "template_dir must be non-null non-empty UTF-8") };
        return -1;
    };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(dst) = (unsafe { read_non_empty_utf8_cstr(prefix) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "prefix must be non-null non-empty UTF-8") };
        return -1;
    };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(wine) = (unsafe { read_non_empty_utf8_cstr(wine_dir) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "wine_dir must be non-null non-empty UTF-8") };
        return -1;
    };
    match prefix_ops::clone_from_template(Path::new(tpl), Path::new(dst), Path::new(wine)) {
        Ok(()) => 0,
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &err.to_string()) };
            -3
        }
    }
}

/// 将 `wine_dir` 中的 PE 模块、驱动、`explorer.exe`、NLS 与 WinMD 链接到 `prefix`。
///
/// 返回值：
/// - `0`：成功，若 `out_error` 非空则写入 `NULL`；
/// - `-1`：参数无效；
/// - `-3`：I/O 失败。
///
/// # Safety
/// 非空输入指针须分别指向以 NUL 结尾的可读字符串；非空 `out_error` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_prefix_sync_runtime_links(
    prefix: *const c_char,
    wine_dir: *const c_char,
    out_error: *mut *mut c_char,
) -> i32 {
    // SAFETY: `out_error` 非空时由调用方保证有效可写。
    unsafe { init_optional_out(out_error) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(dst) = (unsafe { read_non_empty_utf8_cstr(prefix) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "prefix must be non-null non-empty UTF-8") };
        return -1;
    };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(wine) = (unsafe { read_non_empty_utf8_cstr(wine_dir) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "wine_dir must be non-null non-empty UTF-8") };
        return -1;
    };
    match prefix_ops::sync_runtime_links(Path::new(dst), Path::new(wine)) {
        Ok(()) => 0,
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &err.to_string()) };
            -3
        }
    }
}

/// 向 `prefix/.update-timestamp` 原子写入 `"disable\n"` 以禁用 Wine 自动升级。
///
/// 返回值：
/// - `0`：成功，若 `out_error` 非空则写入 `NULL`；
/// - `-1`：参数无效；
/// - `-3`：I/O 失败。
///
/// # Safety
/// 非空 `prefix` 须指向以 NUL 结尾的可读字符串；非空 `out_error` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_prefix_disable_auto_update(
    prefix: *const c_char,
    out_error: *mut *mut c_char,
) -> i32 {
    // SAFETY: `out_error` 非空时由调用方保证有效可写。
    unsafe { init_optional_out(out_error) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(dst) = (unsafe { read_non_empty_utf8_cstr(prefix) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "prefix must be non-null non-empty UTF-8") };
        return -1;
    };
    match prefix_ops::disable_wine_auto_update(Path::new(dst)) {
        Ok(()) => 0,
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &err.to_string()) };
            -3
        }
    }
}

/// 移除模板目录中的常规 PE/NLS 二进制文件（保留子目录与符号链接）。
///
/// 返回值：
/// - `0`：成功，若 `out_error` 非空则写入 `NULL`；
/// - `-1`：参数无效；
/// - `-3`：I/O 失败。
///
/// # Safety
/// 非空 `dir` 须指向以 NUL 结尾的可读字符串；非空 `out_error` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_prefix_strip_template_binaries(
    dir: *const c_char,
    out_error: *mut *mut c_char,
) -> i32 {
    // SAFETY: `out_error` 非空时由调用方保证有效可写。
    unsafe { init_optional_out(out_error) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(dir_str) = (unsafe { read_non_empty_utf8_cstr(dir) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "dir must be non-null non-empty UTF-8") };
        return -1;
    };
    match prefix_ops::strip_template_binaries(Path::new(dir_str)) {
        Ok(()) => 0,
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &err.to_string()) };
            -3
        }
    }
}

/// 按 `LaunchPlan` JSON 清理过期游戏字体、准备环境变量目录并原子写入计划文本文件。
///
/// 返回值：
/// - `0`：成功，若 `out_error` 非空则写入 `NULL`；
/// - `-1`：参数无效；
/// - `-2`：`plan_json` JSON 反序列化失败；
/// - `-3`：I/O 失败。
///
/// # Safety
/// 非空输入指针须分别指向以 NUL 结尾的可读字符串；非空 `out_error` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_prefix_prepare_planned_files_json(
    prefix: *const c_char,
    plan_json: *const c_char,
    out_error: *mut *mut c_char,
) -> i32 {
    // SAFETY: `out_error` 非空时由调用方保证有效可写。
    unsafe { init_optional_out(out_error) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(dst) = (unsafe { read_non_empty_utf8_cstr(prefix) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "prefix must be non-null non-empty UTF-8") };
        return -1;
    };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(raw) = (unsafe { read_utf8_cstr(plan_json) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "plan_json must be non-null valid UTF-8") };
        return -1;
    };
    let plan: LaunchPlan = match serde_json::from_str(raw) {
        Ok(v) => v,
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &format!("invalid plan_json: {err}")) };
            return -2;
        }
    };
    match prefix_ops::prepare_planned_files(Path::new(dst), &plan) {
        Ok(()) => 0,
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &err.to_string()) };
            -3
        }
    }
}

/// 将单个文件暂存到 `prefix` 内的 `target_in_prefix`。
///
/// `mode` 取值：`0 = Copy`，`1 = SymlinkOrCopy`，其他值返回 `-1`。
/// `force_copy` 非零时即使已有相同内容的常规文件也会强制覆盖或重建链接。
///
/// 返回值：
/// - `0`：成功，若 `out_error` 非空则写入 `NULL`；
/// - `-1`：参数或 `mode` 无效；
/// - `-3`：I/O 失败。
///
/// # Safety
/// 非空输入指针须分别指向以 NUL 结尾的可读字符串；非空 `out_error` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_prefix_stage_file(
    prefix: *const c_char,
    source_path: *const c_char,
    target_in_prefix: *const c_char,
    mode: i32,
    force_copy: i32,
    out_error: *mut *mut c_char,
) -> i32 {
    // SAFETY: `out_error` 非空时由调用方保证有效可写。
    unsafe { init_optional_out(out_error) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(dst) = (unsafe { read_non_empty_utf8_cstr(prefix) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "prefix must be non-null non-empty UTF-8") };
        return -1;
    };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(src) = (unsafe { read_non_empty_utf8_cstr(source_path) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "source_path must be non-null non-empty UTF-8") };
        return -1;
    };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(target) = (unsafe { read_non_empty_utf8_cstr(target_in_prefix) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe {
            write_optional_error(
                out_error,
                "target_in_prefix must be non-null non-empty UTF-8",
            )
        };
        return -1;
    };
    let stage_mode = match mode {
        0 => StageMode::Copy,
        1 => StageMode::SymlinkOrCopy,
        _ => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe {
                write_optional_error(
                    out_error,
                    &format!("invalid stage mode {mode} (expected 0=Copy or 1=SymlinkOrCopy)"),
                )
            };
            return -1;
        }
    };
    match prefix_ops::stage_file_to_prefix(
        Path::new(dst),
        Path::new(src),
        target,
        stage_mode,
        force_copy != 0,
    ) {
        Ok(()) => 0,
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &err.to_string()) };
            -3
        }
    }
}

/// 按 `LaunchPlan` JSON 原子更新 `prefix` 内的实时目标帧率控制文件。
///
/// `fps <= 0` 写入 `0`（不限帧），正值由 [`prefix_ops::update_live_target_fps`] 限幅到 `15..=120`。
///
/// 返回值：
/// - `0`：成功，若 `out_error` 非空则写入 `NULL`；
/// - `-1`：参数无效；
/// - `-2`：`plan_json` JSON 反序列化失败；
/// - `-3`：I/O 失败；
/// - `-4`：当前启动方案不支持实时帧率控制（[`io::ErrorKind::Unsupported`]）。
///
/// # Safety
/// 非空输入指针须分别指向以 NUL 结尾的可读字符串；非空 `out_error` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_prefix_update_live_fps_json(
    prefix: *const c_char,
    plan_json: *const c_char,
    fps: i32,
    out_error: *mut *mut c_char,
) -> i32 {
    // SAFETY: `out_error` 非空时由调用方保证有效可写。
    unsafe { init_optional_out(out_error) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(dst) = (unsafe { read_non_empty_utf8_cstr(prefix) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "prefix must be non-null non-empty UTF-8") };
        return -1;
    };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(raw) = (unsafe { read_utf8_cstr(plan_json) }) else {
        // SAFETY: `out_error` 非空时由调用方保证有效可写。
        unsafe { write_optional_error(out_error, "plan_json must be non-null valid UTF-8") };
        return -1;
    };
    let plan: LaunchPlan = match serde_json::from_str(raw) {
        Ok(v) => v,
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &format!("invalid plan_json: {err}")) };
            return -2;
        }
    };
    let target_fps = if fps <= 0 { 0u32 } else { fps as u32 };
    match prefix_ops::update_live_target_fps(Path::new(dst), &plan, target_fps) {
        Ok(_) => 0,
        Err(err) if err.kind() == io::ErrorKind::Unsupported => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &err.to_string()) };
            -4
        }
        Err(err) => {
            // SAFETY: `out_error` 非空时由调用方保证有效可写。
            unsafe { write_optional_error(out_error, &err.to_string()) };
            -3
        }
    }
}

/// 解析 OpenType/TrueType/TTC 字体文件中的全部唯一族名列表并序列化为 UTF-8 JSON 数组。
///
/// 返回值：
/// - `0`：成功，向 `out_json` 写出 JSON 字符串数组（例如 `["Noto Sans CJK JP","Noto Sans CJK SC"]`），
///   由 [`umeshu_host_free_string`] 释放；
/// - `-1`：参数为空、空路径或非法 UTF-8；
/// - `-3`：文件读取失败或序列化失败。
///
/// # Safety
/// 非空 `font_path` 须指向以 NUL 结尾的可读字符串；`out_json` 须指向独立、对齐且可写的指针空间。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_font_families_json(
    font_path: *const c_char,
    out_json: *mut *mut c_char,
) -> i32 {
    if out_json.is_null() {
        return -1;
    }
    // SAFETY: 输出可写，初始值可以未初始化。
    unsafe { out_json.write(std::ptr::null_mut()) };
    // SAFETY: 调用方保证非空输入字符串有效且以 NUL 结尾。
    let Some(path) = (unsafe { read_non_empty_utf8_cstr(font_path) }) else {
        return -1;
    };
    let Ok(families) = umeshu_font::read_font_families(Path::new(path)) else {
        return -3;
    };
    match serde_json::to_string(&families) {
        Ok(json) => {
            // SAFETY: 输出指针有效，调用方取得字符串所有权。
            unsafe { out_json.write(into_c_string(&json).into_raw()) };
            0
        }
        Err(_) => -3,
    }
}

/// 释放上述 FFI 函数分配的堆字符串，允许传入空指针。
///
/// # Safety
/// 非空指针须原样来自本模块的字符串输出函数，字符串长度须保持不变，每个字符串只能释放一次。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_host_free_string(ptr: *mut c_char) {
    if !ptr.is_null() {
        // SAFETY: 调用方交还 CString::into_raw 转出的字符串。
        drop(unsafe { CString::from_raw(ptr) });
    }
}

/// 返回包含 ARM64EC 代码的 DLL 标志，文件无效或不可访问时返回零。
///
/// # Safety
/// 非空指针须指向以 NUL 结尾的可读字符串。
#[unsafe(no_mangle)]
pub unsafe extern "C" fn umeshu_profile_is_arm64ec_dll(path: *const c_char) -> i32 {
    // SAFETY: 调用者保证字符串以 NUL 结尾且可读。
    let Some(path) = (unsafe { read_non_empty_utf8_cstr(path) }) else {
        return 0;
    };
    i32::from(umeshu_profile::is_arm64ec_dll(Path::new(path)))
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
            assert_eq!(umeshu_profile_is_arm64ec_dll(ptr::null()), 0);
            assert_eq!(umeshu_profile_is_arm64ec_dll(c"".as_ptr()), 0);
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
            let raw = detect(dir).unwrap();
            let facts: GameFacts = serde_json::from_str(&raw).unwrap();
            assert_eq!(facts.schema_version, umeshu_profile::PROFILE_SCHEMA_VERSION);
            assert_eq!(facts.primary_executable, "chs.exe");
            assert_eq!(facts.executables.len(), 2);
            assert_eq!(facts.executables[0].rel_path, "chs.exe");
            assert_eq!(facts.executables[1].rel_path, "game.exe");
            assert_eq!(facts.arch, ExecutableArch::X86);
            assert_eq!(facts.engine, umeshu_profile::EngineKind::Kirikiri);
            assert_eq!(
                facts.detected_locale,
                umeshu_profile::TextLocale::SimplifiedChineseGbk
            );
            assert_eq!(
                facts.recommended_graphics,
                umeshu_profile::GraphicsPath::CncDdraw
            );
            assert_eq!(facts.proxy_dlls, vec!["version"]);
            assert!(facts.bundled_fonts.is_empty());
            assert!(!facts.bundled_configs.has_ddraw_ini);
            assert!(!facts.bundled_configs.has_dxvk_conf);
            assert!(facts.disc_images.is_empty());
        });
    }

    #[test]
    fn c_profile_detects_unity_and_escapes_executable() {
        with_game_dir(|dir| {
            std::fs::create_dir(dir.join("bin")).unwrap();
            let exe_rel = "bin/星\"\\\n\t\u{1f}.exe";
            std::fs::write(dir.join(exe_rel), pe(0x8664)).unwrap();
            for name in ["UnityPlayer.dll", "GameAssembly.dll"] {
                std::fs::write(dir.join(name), []).unwrap();
            }
            let raw = detect(dir).unwrap();
            assert!(raw.contains(r#""primary_executable":"bin/星\"\\\n\t\u001f.exe""#));
            let facts: GameFacts = serde_json::from_str(&raw).unwrap();
            assert_eq!(facts.schema_version, umeshu_profile::PROFILE_SCHEMA_VERSION);
            assert_eq!(facts.primary_executable, exe_rel);
            assert_eq!(facts.arch, ExecutableArch::X64);
            assert_eq!(facts.engine, umeshu_profile::EngineKind::UnityIl2Cpp);
            assert_eq!(facts.detected_locale, umeshu_profile::TextLocale::Utf8);
            assert_eq!(
                facts.recommended_graphics,
                umeshu_profile::GraphicsPath::DxvkVulkan
            );
            assert!(facts.proxy_dlls.is_empty());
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
    fn c_session_set_scaling_mode_updates_viewport_and_validates_args() {
        let session = umeshu_host_session_new(640, 480);
        let mut rect = [-1; 4];
        let (mut x, mut y, mut tile) = (0, 0, 0);
        // SAFETY: 句柄独占使用并最终释放一次；输出缓冲区独立对齐可写。
        unsafe {
            assert_eq!(
                umeshu_host_session_set_scaling_mode(ptr::null_mut(), 0, rect.as_mut_ptr()),
                -1
            );
            assert_eq!(
                umeshu_host_session_set_scaling_mode(session, 4, rect.as_mut_ptr()),
                -1
            );
            assert_eq!(
                umeshu_host_session_set_scaling_mode(session, u32::MAX, ptr::null_mut()),
                -1
            );
            // 视图尚未设置时切换为 Integer 返回 0，且不修改 rect
            assert_eq!(
                umeshu_host_session_set_scaling_mode(session, 1, rect.as_mut_ptr()),
                0
            );
            assert_eq!(rect, [-1; 4]);
            assert_eq!(
                umeshu_host_session_set_view_size(session, 2400, 1080, rect.as_mut_ptr()),
                1
            );
            assert_eq!(rect, [560, 60, 1280, 960]);

            // Stretch
            assert_eq!(
                umeshu_host_session_set_scaling_mode(session, 2, rect.as_mut_ptr()),
                1
            );
            assert_eq!(rect, [0, 0, 2400, 1080]);
            assert_eq!(
                umeshu_host_session_map_touch(session, 600.0, 270.0, &mut x, &mut y, &mut tile),
                1
            );
            assert_eq!((x, y, tile), (160, 120, 5));

            // Fill
            assert_eq!(
                umeshu_host_session_set_scaling_mode(session, 3, rect.as_mut_ptr()),
                1
            );
            assert_eq!(rect, [0, -360, 2400, 1800]);
            assert_eq!(
                umeshu_host_session_map_touch(session, 0.0, 0.0, &mut x, &mut y, &mut tile),
                1
            );
            assert_eq!((x, y, tile), (0, 96, 0));

            // Fit
            assert_eq!(
                umeshu_host_session_set_scaling_mode(session, 0, rect.as_mut_ptr()),
                1
            );
            assert_eq!(rect, [480, 0, 1440, 1080]);

            // 允许 out_rect4 为 NULL（仅更新模式，返回 0）
            assert_eq!(
                umeshu_host_session_set_scaling_mode(session, 1, ptr::null_mut()),
                0
            );
            assert_eq!(
                umeshu_host_session_map_touch(
                    session,
                    560.0 + 640.0,
                    60.0 + 480.0,
                    &mut x,
                    &mut y,
                    &mut tile
                ),
                1
            );
            assert_eq!((x, y, tile), (320, 240, 10));

            umeshu_host_session_free(session);
        }
    }

    #[test]
    fn c_profile_migrate_legacy_json_handles_legacy_v1_and_errors() {
        let legacy = CString::new(
            r#"{
                "executable": "chs.exe",
                "arch": "x86",
                "engine": "siglus",
                "locale": "zh_cn_gbk",
                "graphics": "dxvk_vulkan",
                "dll_overrides": [{"dll": "version", "mode": "native,builtin"}],
                "extra_args": ["--windowed"],
                "fex_tso_enabled": false,
                "prefer_turnip_driver": true
            }"#,
        )
        .unwrap();
        let future =
            CString::new(r#"{"schema_version": 99, "primary_executable": "game.exe"}"#).unwrap();
        let malformed = CString::new("{not valid json").unwrap();

        // SAFETY: 所有输入字符串均以 NUL 结尾，输出指针可写，返回字符串仅释放一次。
        unsafe {
            let mut out = ptr::dangling_mut();
            assert_eq!(
                umeshu_profile_migrate_legacy_json(legacy.as_ptr(), &mut out),
                0
            );
            assert!(!out.is_null());
            let json = CStr::from_ptr(out).to_str().unwrap().to_owned();
            umeshu_host_free_string(out);
            let migrated: umeshu_profile::MigratedProfile = serde_json::from_str(&json).unwrap();
            assert_eq!(migrated.facts.primary_executable, "chs.exe");
            assert_eq!(
                migrated.facts.engine,
                umeshu_profile::EngineKind::SiglusEngine
            );
            assert_eq!(migrated.settings.turnip, umeshu_profile::TriState::On);
            assert_eq!(migrated.settings.extra_args, vec!["--windowed"]);

            // 不支持的 schema_version -> -2
            let mut out = ptr::dangling_mut();
            assert_eq!(
                umeshu_profile_migrate_legacy_json(future.as_ptr(), &mut out),
                -2
            );
            assert!(out.is_null());

            // 解析失败 -> -3
            let mut out = ptr::dangling_mut();
            assert_eq!(
                umeshu_profile_migrate_legacy_json(malformed.as_ptr(), &mut out),
                -3
            );
            assert!(out.is_null());

            // 无效参数 -> -1
            for bad in [ptr::null(), c"\xff".as_ptr()] {
                let mut out = ptr::dangling_mut();
                assert_eq!(umeshu_profile_migrate_legacy_json(bad, &mut out), -1);
                assert!(out.is_null());
            }
            assert_eq!(
                umeshu_profile_migrate_legacy_json(legacy.as_ptr(), ptr::null_mut()),
                -1
            );
        }
    }

    fn take_c_string(ptr: *mut c_char) -> String {
        assert!(!ptr.is_null());
        // SAFETY: 指针由 FFI 字符串输出函数分配且非空，复制后立即交还释放。
        unsafe {
            let text = CStr::from_ptr(ptr).to_str().unwrap().to_owned();
            umeshu_host_free_string(ptr);
            text
        }
    }

    #[test]
    fn diagnostic_token_owns_socket_and_classifies_host_only_failures() {
        use serde_json::{Value, from_str};
        let root = CString::new(std::env::temp_dir().to_str().unwrap()).unwrap();
        // SAFETY: All inputs are null or live, NUL-terminated C strings.
        unsafe {
            assert!(umeshu_host_diagnostics_open(ptr::null()).is_null());
            let info: Value = from_str(&take_c_string(umeshu_host_diagnostics_open(root.as_ptr()))).unwrap();
            let token = info["handle"].as_u64().unwrap();
            let socket = Path::new(info["socket"].as_str().unwrap());
            assert!(socket.exists());
            let snapshot: Value = from_str(&take_c_string(umeshu_host_diagnostics_read(token,c"{}".as_ptr(),0))).unwrap();
            assert_eq!(snapshot["schema_version"],1);
            let context = c"{\"exit_code\":7}";
            let result: Value = from_str(&take_c_string(umeshu_host_diagnostics_read(token, context.as_ptr(),1))).unwrap();
            assert_eq!(result["events"][0]["code"],"host.process.exit");
            assert!(!socket.exists());
            assert!(umeshu_host_diagnostics_read(token, context.as_ptr(),1).is_null());
            assert!(umeshu_host_diagnostics_read(0, ptr::null(),1).is_null());
        }
    }

    #[test]
    fn upscaler_codes_match_the_display_abi() {
        use umeshu_display::UpscalerMode as Display;
        use umeshu_profile::UpscalerMode as Profile;

        for (raw, profile, display) in [
            (0, Profile::Off, Display::Off),
            (1, Profile::Fsr1, Display::Fsr1),
            (2, Profile::Anime4kFast, Display::Anime4kFast),
        ] {
            assert_eq!(profile.to_raw(), raw);
            assert_eq!(display.to_raw(), raw);
            assert_eq!(Profile::from_raw(display.to_raw()), Some(profile));
            assert_eq!(Display::from_raw(profile.to_raw()), Some(display));
        }
        for raw in [3, u32::MAX] {
            assert_eq!(Profile::from_raw(raw), None);
            assert_eq!(Display::from_raw(raw), None);
        }
    }

    #[test]
    fn c_launch_plan_with_overrides_json_preserves_the_plan_contract() {
        let facts = CString::new(serde_json::to_string(&sample_facts()).unwrap()).unwrap();
        let settings = c"{}";
        let caps = c"{}";
        // SAFETY: All non-null strings live through each call and out is writable.
        unsafe {
            let mut out = ptr::null_mut();
            assert_eq!(
                umeshu_launch_plan_json(facts.as_ptr(), settings.as_ptr(), caps.as_ptr(), &mut out),
                0
            );
            let original = take_c_string(out);
            for input in [ptr::null(), c"".as_ptr(), c"{}".as_ptr()] {
                assert_eq!(
                    umeshu_launch_plan_with_overrides_json(
                        facts.as_ptr(),
                        settings.as_ptr(),
                        input,
                        caps.as_ptr(),
                        &mut out,
                    ),
                    0
                );
                assert_eq!(take_c_string(out), original);
            }
            let overrides = cr#"{"frame_rate_cap":45,"windows_version":"win7"}"#;
            assert_eq!(
                umeshu_launch_plan_with_overrides_json(
                    facts.as_ptr(),
                    settings.as_ptr(),
                    overrides.as_ptr(),
                    caps.as_ptr(),
                    &mut out,
                ),
                0
            );
            let response: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
            let plan: LaunchPlan = serde_json::from_value(response["ok"].clone()).unwrap();
            assert!(
                plan.write_files
                    .iter()
                    .any(|f| f.contents.contains("maxfps=45\n"))
            );
            assert!(plan.registry.iter().any(|e| e.name == "Version"
                && e.value == umeshu_launch::RegistryValue::String("win7".into())));

            for (input, code, message) in [
                (c"\xff", -1, "overrides_json"),
                (c"{", -2, "overrides_json"),
                (cr#"{"frame_rate_cap":14}"#, -3, "frame_rate_cap"),
                (cr#"{"schema_version":99}"#, -3, "launch_overrides"),
            ] {
                assert_eq!(
                    umeshu_launch_plan_with_overrides_json(
                        facts.as_ptr(),
                        settings.as_ptr(),
                        input.as_ptr(),
                        caps.as_ptr(),
                        &mut out,
                    ),
                    code
                );
                let error: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
                assert!(error["error"].as_str().unwrap().contains(message));
            }
            assert_eq!(
                umeshu_launch_plan_with_overrides_json(
                    facts.as_ptr(),
                    settings.as_ptr(),
                    ptr::null(),
                    caps.as_ptr(),
                    ptr::null_mut(),
                ),
                -1
            );
        }
    }

    #[test]
    fn c_launch_plan_json_returns_ok_and_error_envelopes() {
        let mut facts = sample_facts();
        facts.proxy_dlls.push("version".into());
        let facts_c = CString::new(serde_json::to_string(&facts).unwrap()).unwrap();
        let settings_c = CString::new("{}").unwrap();
        let caps_c = CString::new(serde_json::to_string(&DeviceCaps::default()).unwrap()).unwrap();

        // SAFETY: 所有 C 字符串有效，输出指针独立可写。
        unsafe {
            // 成功路径：{"ok": <LaunchPlan>}
            let mut out = ptr::dangling_mut();
            assert_eq!(
                umeshu_launch_plan_json(
                    facts_c.as_ptr(),
                    settings_c.as_ptr(),
                    caps_c.as_ptr(),
                    &mut out
                ),
                0
            );
            let env_val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
            let plan: LaunchPlan = serde_json::from_value(env_val["ok"].clone()).unwrap();
            assert_eq!(plan.executable, "game.exe");
            assert!(plan.env.contains_key("WINEDLLOVERRIDES"));

            // 空指针 / 非 UTF-8 参数 -> -1 且写出 {"error": ...}
            let mut out = ptr::dangling_mut();
            assert_eq!(
                umeshu_launch_plan_json(
                    ptr::null(),
                    settings_c.as_ptr(),
                    caps_c.as_ptr(),
                    &mut out
                ),
                -1
            );
            let err_val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
            assert!(err_val["error"].as_str().unwrap().contains("facts_json"));

            // JSON 解析错误 -> -2 且写出 {"error": ...}
            let bad_json = CString::new("{bad").unwrap();
            let mut out = ptr::dangling_mut();
            assert_eq!(
                umeshu_launch_plan_json(
                    facts_c.as_ptr(),
                    bad_json.as_ptr(),
                    caps_c.as_ptr(),
                    &mut out
                ),
                -2
            );
            let err_val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
            assert!(err_val["error"].as_str().unwrap().contains("settings_json"));

            // 规划校验错误（路径穿越）-> -3 且写出 {"error": ...}
            let evil_settings = CString::new(r#"{"executable": "../escape.exe"}"#).unwrap();
            let mut out = ptr::dangling_mut();
            assert_eq!(
                umeshu_launch_plan_json(
                    facts_c.as_ptr(),
                    evil_settings.as_ptr(),
                    caps_c.as_ptr(),
                    &mut out
                ),
                -3
            );
            let err_val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
            assert!(err_val["error"].as_str().unwrap().contains(".."));

            // out_json 为空 -> -1
            assert_eq!(
                umeshu_launch_plan_json(
                    facts_c.as_ptr(),
                    settings_c.as_ptr(),
                    caps_c.as_ptr(),
                    ptr::null_mut()
                ),
                -1
            );
        }
    }

    #[test]
    fn c_launch_validate_plan_json_accepts_valid_and_rejects_tampered() {
        let valid_plan = sample_launch_plan();
        let valid_c = CString::new(serde_json::to_string(&valid_plan).unwrap()).unwrap();

        let mut tampered_traversal = valid_plan.clone();
        tampered_traversal.executable = "../../etc/passwd".to_string();
        let traversal_c =
            CString::new(serde_json::to_string(&tampered_traversal).unwrap()).unwrap();

        let mut tampered_nul = valid_plan;
        tampered_nul.executable = "bad\0name.exe".to_string();
        let nul_c = CString::new(serde_json::to_string(&tampered_nul).unwrap()).unwrap();

        let bad_json = CString::new("not json").unwrap();

        // SAFETY: 输入指针指向以 NUL 结尾的 C 字符串，输出指针可写或为空。
        unsafe {
            // 合法方案返回 0 且 *out_error == NULL
            let mut err = ptr::dangling_mut();
            assert_eq!(
                umeshu_launch_validate_plan_json(valid_c.as_ptr(), &mut err),
                0
            );
            assert!(err.is_null());
            assert_eq!(
                umeshu_launch_validate_plan_json(valid_c.as_ptr(), ptr::null_mut()),
                0
            );

            // 路径穿越被拒绝 -> -3 且返回具体错误信息
            let mut err = ptr::dangling_mut();
            assert_eq!(
                umeshu_launch_validate_plan_json(traversal_c.as_ptr(), &mut err),
                -3
            );
            assert!(take_c_string(err).contains(".."));

            // 含 NUL 字节的非法路径不发生 panic，返回 -3
            let mut err = ptr::dangling_mut();
            assert_eq!(
                umeshu_launch_validate_plan_json(nul_c.as_ptr(), &mut err),
                -3
            );
            assert!(take_c_string(err).contains("NUL"));

            // JSON 解析错误 -> -2
            let mut err = ptr::dangling_mut();
            assert_eq!(
                umeshu_launch_validate_plan_json(bad_json.as_ptr(), &mut err),
                -2
            );
            assert!(take_c_string(err).contains("invalid plan_json"));

            // 空指针 -> -1（同时支持 out_error 为 NULL）
            let mut err = ptr::dangling_mut();
            assert_eq!(umeshu_launch_validate_plan_json(ptr::null(), &mut err), -1);
            assert!(take_c_string(err).contains("plan_json"));
            assert_eq!(
                umeshu_launch_validate_plan_json(ptr::null(), ptr::null_mut()),
                -1
            );
        }
    }

    #[test]
    fn c_font_families_json_reads_valid_font_and_rejects_invalid_args() {
        let dir = std::env::temp_dir().join(format!(
            "umeshu-host-ffi-font-families-{}",
            std::process::id()
        ));
        std::fs::create_dir_all(&dir).unwrap();
        let ttf = dir.join("sample.ttf");
        let name = umeshu_font::sfnt::build_name_table("Umeshu Sample Font");
        let head = vec![0x55u8; 54];
        let head_off = umeshu_font::sfnt::align4(12 + 2 * 16);
        let name_off = umeshu_font::sfnt::align4(head_off + head.len());
        let records = [
            umeshu_font::TableRecord {
                tag: *b"head",
                checksum: umeshu_font::sfnt::opentype_checksum(&head),
                offset: head_off as u32,
                length: head.len() as u32,
            },
            umeshu_font::TableRecord {
                tag: umeshu_font::sfnt::NAME_TAG,
                checksum: umeshu_font::sfnt::opentype_checksum(&name),
                offset: name_off as u32,
                length: name.len() as u32,
            },
        ];
        let mut bytes = Vec::new();
        umeshu_font::sfnt::write_sfnt_directory(
            &mut bytes,
            umeshu_font::sfnt::SFNT_TRUETYPE,
            &records,
        )
        .unwrap();
        bytes.resize(head_off, 0);
        bytes.extend_from_slice(&head);
        bytes.resize(name_off, 0);
        bytes.extend_from_slice(&name);
        std::fs::write(&ttf, &bytes).unwrap();

        let path_c = CString::new(ttf.to_str().unwrap()).unwrap();
        let missing_c = CString::new(dir.join("missing.ttf").to_str().unwrap()).unwrap();
        // SAFETY: 传入有效 C 字符串与可写输出指针，返回字符串交还 umeshu_host_free_string。
        unsafe {
            assert_eq!(
                umeshu_host_font_families_json(path_c.as_ptr(), ptr::null_mut()),
                -1
            );
            let mut out = ptr::dangling_mut();
            assert_eq!(umeshu_host_font_families_json(ptr::null(), &mut out), -1);
            assert!(out.is_null());
            assert_eq!(
                umeshu_host_font_families_json(missing_c.as_ptr(), &mut out),
                -3
            );
            assert!(out.is_null());
            assert_eq!(
                umeshu_host_font_families_json(path_c.as_ptr(), &mut out),
                0
            );
            let parsed: Vec<String> = serde_json::from_str(&take_c_string(out)).unwrap();
            assert_eq!(parsed, vec!["Umeshu Sample Font".to_string()]);
        }
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn c_launch_settings_schema_json_exports_schema() {
        // SAFETY: 输出指针可写，返回字符串由 umeshu_host_free_string 释放。
        unsafe {
            assert_eq!(umeshu_launch_settings_schema_json(ptr::null_mut()), -1);
            let mut out = ptr::dangling_mut();
            assert_eq!(umeshu_launch_settings_schema_json(&mut out), 0);
            let json = take_c_string(out);
            let parsed: serde_json::Value = serde_json::from_str(&json).unwrap();
            let expected = serde_json::to_value(umeshu_launch::settings_schema()).unwrap();
            assert_eq!(parsed, expected);
        }
    }

    #[test]
    fn c_launch_resolve_display_plan_matches_launch_planner_and_rejects_invalid_args() {
        let (mut w, mut h, mut mhz) = (0u32, 0u32, 0u32);
        // SAFETY: 各输出指针均为独立、对齐且可写的栈变量；空指针分支仅验证参数校验。
        unsafe {
            assert_eq!(
                umeshu_launch_resolve_display_plan(0, 0, 0, 0, 0, ptr::null_mut(), &mut h, &mut mhz),
                -1
            );
            assert_eq!(
                umeshu_launch_resolve_display_plan(0, 0, 0, 0, 0, &mut w, ptr::null_mut(), &mut mhz),
                -1
            );
            assert_eq!(
                umeshu_launch_resolve_display_plan(0, 0, 0, 0, 0, &mut w, &mut h, ptr::null_mut()),
                -1
            );
            assert_eq!(
                umeshu_launch_resolve_display_plan(3024, 1964, 120_000, 1280, 0, &mut w, &mut h, &mut mhz),
                -1
            );
            assert_eq!(
                umeshu_launch_resolve_display_plan(3024, 1964, 120_000, 0, 720, &mut w, &mut h, &mut mhz),
                -1
            );

            for (sw, sh, smhz, vw, vh, ew, eh, emhz) in [
                (0, 0, 0, 0, 0, 1920, 1080, 60_000),
                (3024, 1964, 120_000, 0, 0, 3024, 1964, 120_000),
                (1440, 2560, 144_000, 0, 0, 2560, 1440, 144_000),
                (1440, 900, 60_000, 0, 0, 1920, 1080, 60_000),
                (3024, 1964, 120_000, 1280, 720, 1280, 720, 120_000),
                (0, 0, 0, 2560, 1440, 2560, 1440, 60_000),
            ] {
                assert_eq!(
                    umeshu_launch_resolve_display_plan(sw, sh, smhz, vw, vh, &mut w, &mut h, &mut mhz),
                    0
                );
                assert_eq!((w, h, mhz), (ew, eh, emhz));
            }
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

    fn link_status(prefix: &CStr, dll_dir: *const c_char, server: &CStr) -> (i32, String) {
        let mut out = ptr::dangling_mut();
        // SAFETY: 输入为有效 C 字符串或空指针，输出可写；读取后立即释放。
        unsafe {
            let status = umeshu_host_link_prefix_modules(
                prefix.as_ptr(),
                dll_dir,
                server.as_ptr(),
                &mut out,
            );
            assert!(!out.is_null());
            let json = CStr::from_ptr(out).to_str().unwrap().to_owned();
            umeshu_host_free_string(out);
            (status, json)
        }
    }

    #[test]
    fn c_link_prefix_modules_reports_status() {
        with_game_dir(|dir| {
            let dll_dir = dir.join("lib/wine");
            std::fs::create_dir_all(dll_dir.join("i386-windows")).unwrap();
            let server = dir.join("libwineserver.so");
            let prefix = CString::new(dir.join("prefix").to_str().unwrap()).unwrap();
            let dll = CString::new(dll_dir.to_str().unwrap()).unwrap();
            let server_c = CString::new(server.to_str().unwrap()).unwrap();

            // SAFETY: 输出为空时函数直接返回，不解引用任何指针。
            let status = unsafe {
                umeshu_host_link_prefix_modules(
                    prefix.as_ptr(),
                    dll.as_ptr(),
                    server_c.as_ptr(),
                    ptr::null_mut(),
                )
            };
            assert_eq!(status, -1);
            let (status, json) = link_status(&prefix, ptr::null(), &server_c);
            assert_eq!(status, -1);
            assert!(json.contains("error"));

            let (status, json) = link_status(&prefix, dll.as_ptr(), &server_c);
            assert_eq!(status, -3, "{json}");

            std::fs::write(&server, b"no marker").unwrap();
            let (status, json) = link_status(&prefix, dll.as_ptr(), &server_c);
            assert_eq!(status, -2, "{json}");

            std::fs::write(&server, crate::prefix_links::MODULE_LINKS_FEATURE).unwrap();
            let (status, json) = link_status(&prefix, dll.as_ptr(), &server_c);
            assert_eq!(status, 0, "{json}");
            let report: serde_json::Value = serde_json::from_str(&json).unwrap();
            assert_eq!(report["linked"], 0);
            assert_eq!(report["bytes_saved"], 0);
        });
    }

    fn sample_facts() -> GameFacts {
        GameFacts {
            schema_version: umeshu_profile::PROFILE_SCHEMA_VERSION,
            primary_executable: "game.exe".to_string(),
            executables: vec![],
            arch: ExecutableArch::X86,
            engine: umeshu_profile::EngineKind::Kirikiri,
            engine_version: None,
            archive_formats: vec![],
            detected_locale: umeshu_profile::TextLocale::JapaneseShiftJis,
            recommended_graphics: umeshu_profile::GraphicsPath::CncDdraw,
            proxy_dlls: vec![],
            bundled_fonts: vec![],
            bundled_configs: umeshu_profile::BundledConfigs::default(),
            missing_runtime_dlls: Vec::new(),
            disc_images: vec![],
        }
    }

    fn sample_launch_plan() -> LaunchPlan {
        let facts = sample_facts();
        umeshu_launch::plan(&facts, &GameSettings::default(), &DeviceCaps::default()).unwrap()
    }

    #[test]
    fn c_launch_apply_overrides_json_merges_and_validates() {
        let base_plan = sample_launch_plan();
        let plan_c = CString::new(serde_json::to_string(&base_plan).unwrap()).unwrap();
        let overrides_c = CString::new(
            r#"{
                "prefix_id": "custom_prefix",
                "extra_args": ["--windowed"],
                "env_overrides": {"UMESHU_TEST": "1"},
                "dll_overrides": {"d3d9": "n,b"},
                "scaling": "integer",
                "frame_rate_cap": 45
            }"#,
        )
        .unwrap();
        let bad_json = CString::new("{invalid").unwrap();
        let bad_fps = CString::new(r#"{"frame_rate_cap": 10}"#).unwrap();

        // SAFETY: 输入指针指向有效 NUL 结尾字符串或空指针，输出指针独立可写。
        unsafe {
            assert_eq!(
                umeshu_launch_apply_overrides_json(
                    plan_c.as_ptr(),
                    overrides_c.as_ptr(),
                    ptr::null_mut()
                ),
                -1
            );

            let mut out = ptr::dangling_mut();
            assert_eq!(
                umeshu_launch_apply_overrides_json(
                    plan_c.as_ptr(),
                    overrides_c.as_ptr(),
                    &mut out
                ),
                0
            );
            let env_val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
            let merged: LaunchPlan = serde_json::from_value(env_val["ok"].clone()).unwrap();
            assert_eq!(merged.prefix_id, "custom_prefix");
            assert!(merged.args.contains(&"--windowed".to_string()));
            assert_eq!(merged.env.get("UMESHU_TEST").map(String::as_str), Some("1"));
            assert!(
                merged
                    .env
                    .get("WINEDLLOVERRIDES")
                    .unwrap()
                    .contains("d3d9=n,b")
            );
            assert_eq!(merged.presentation.scaling, umeshu_profile::ScalingMode::Integer);
            assert_eq!(merged.live_controls.initial_target_fps, Some(45));

            // Null / invalid UTF-8 -> -1 with {"error": ...}
            let mut out = ptr::dangling_mut();
            assert_eq!(
                umeshu_launch_apply_overrides_json(ptr::null(), overrides_c.as_ptr(), &mut out),
                -1
            );
            let err_val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
            assert!(err_val["error"].as_str().unwrap().contains("plan_json"));

            let mut out = ptr::dangling_mut();
            assert_eq!(
                umeshu_launch_apply_overrides_json(plan_c.as_ptr(), c"\xff".as_ptr(), &mut out),
                -1
            );
            let err_val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
            assert!(err_val["error"].as_str().unwrap().contains("overrides_json"));

            // Malformed JSON -> -2
            let mut out = ptr::dangling_mut();
            assert_eq!(
                umeshu_launch_apply_overrides_json(bad_json.as_ptr(), overrides_c.as_ptr(), &mut out),
                -2
            );
            let err_val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
            assert!(err_val["error"].as_str().unwrap().contains("plan_json"));

            let mut out = ptr::dangling_mut();
            assert_eq!(
                umeshu_launch_apply_overrides_json(plan_c.as_ptr(), bad_json.as_ptr(), &mut out),
                -2
            );
            let err_val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
            assert!(err_val["error"].as_str().unwrap().contains("overrides_json"));

            // Validation failure in apply_overrides -> -3
            let mut out = ptr::dangling_mut();
            assert_eq!(
                umeshu_launch_apply_overrides_json(plan_c.as_ptr(), bad_fps.as_ptr(), &mut out),
                -3
            );
            let err_val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
            assert!(err_val["error"].as_str().unwrap().contains("frame_rate_cap"));
        }
    }

    #[test]
    fn c_registry_patch_and_prune_desktop_services() {
        with_game_dir(|dir| {
            let prefix = dir.join("prefix");
            std::fs::create_dir_all(&prefix).unwrap();
            let prefix_c = CString::new(prefix.to_str().unwrap()).unwrap();
            let entries = vec![
                RegistryEntry {
                    path: r"HKEY_LOCAL_MACHINE\System\CurrentControlSet\Services\bits".to_string(),
                    name: "Start".to_string(),
                    value: umeshu_launch::RegistryValue::Dword(2),
                },
                RegistryEntry {
                    path: r"HKEY_LOCAL_MACHINE\Software\Microsoft\Windows\CurrentVersion\Run"
                        .to_string(),
                    name: "winemenubuilder".to_string(),
                    value: umeshu_launch::RegistryValue::String(
                        r"C:\windows\system32\winemenubuilder.exe -a -r".to_string(),
                    ),
                },
                RegistryEntry {
                    path: r"HKEY_CURRENT_USER\Software\Wine\Drivers".to_string(),
                    name: "Graphics".to_string(),
                    value: umeshu_launch::RegistryValue::String("android".to_string()),
                },
            ];
            let entries_c = CString::new(serde_json::to_string(&entries).unwrap()).unwrap();
            let bad_json = CString::new("not-json").unwrap();
            let file_path = dir.join("regular_file");
            std::fs::write(&file_path, b"not a dir").unwrap();
            let file_c = CString::new(file_path.to_str().unwrap()).unwrap();

            // SAFETY: 所有输入字符串有效，输出指针可写或为空。
            unsafe {
                // Invalid args -> -1
                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_patch_registry_json(ptr::null(), entries_c.as_ptr(), &mut err),
                    -1
                );
                assert!(!take_c_string(err).is_empty());
                assert_eq!(
                    umeshu_host_patch_registry_json(c"".as_ptr(), entries_c.as_ptr(), ptr::null_mut()),
                    -1
                );
                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_patch_registry_json(prefix_c.as_ptr(), ptr::null(), &mut err),
                    -1
                );
                assert!(!take_c_string(err).is_empty());

                // Bad JSON -> -2
                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_patch_registry_json(prefix_c.as_ptr(), bad_json.as_ptr(), &mut err),
                    -2
                );
                assert!(take_c_string(err).contains("entries_json"));

                // I/O failure -> -3 (prefix is a regular file)
                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_patch_registry_json(file_c.as_ptr(), entries_c.as_ptr(), &mut err),
                    -3
                );
                assert!(!take_c_string(err).is_empty());

                // Success -> 0, *out_error == NULL
                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_patch_registry_json(
                        prefix_c.as_ptr(),
                        entries_c.as_ptr(),
                        &mut err
                    ),
                    0
                );
                assert!(err.is_null());
                let system_reg = std::fs::read_to_string(prefix.join("system.reg")).unwrap();
                assert!(system_reg.contains("\"Start\"=dword:00000002"));
                assert!(system_reg.contains("\"winemenubuilder\"="));
                let user_reg = std::fs::read_to_string(prefix.join("user.reg")).unwrap();
                assert!(user_reg.contains("\"Graphics\"=\"android\""));

                // Prune invalid args -> -1
                let mut err = ptr::dangling_mut();
                assert_eq!(umeshu_host_prune_desktop_services(ptr::null(), &mut err), -1);
                assert!(!take_c_string(err).is_empty());
                assert_eq!(
                    umeshu_host_prune_desktop_services(c"".as_ptr(), ptr::null_mut()),
                    -1
                );

                // Prune success -> 0
                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prune_desktop_services(prefix_c.as_ptr(), &mut err),
                    0
                );
                assert!(err.is_null());
                let pruned = std::fs::read_to_string(prefix.join("system.reg")).unwrap();
                assert!(pruned.contains("\"Start\"=dword:00000004"));
                assert!(!pruned.contains("winemenubuilder"));
            }
        });
    }

    #[test]
    fn c_disc_and_game_save_extensions() {
        with_game_dir(|dir| {
            let prefix = dir.join("prefix");
            let game = dir.join("game");
            std::fs::create_dir_all(game.join("Save")).unwrap();
            std::fs::create_dir(&prefix).unwrap();
            let source = game.join("disc.iso");
            let mut iso = vec![0; 19 * 2048];
            for (sector, kind) in [(16, 1), (17, 255)] {
                let block = &mut iso[sector * 2048..];
                block[0] = kind;
                block[1..6].copy_from_slice(b"CD001");
                block[6] = 1;
            }
            let desc = &mut iso[16 * 2048..];
            desc[128..132].copy_from_slice(&[0, 8, 8, 0]);
            desc[156] = 34;
            desc[158..162].copy_from_slice(&18u32.to_le_bytes());
            desc[166..170].copy_from_slice(&2048u32.to_le_bytes());
            desc[181] = 2;
            desc[188] = 1;
            std::fs::write(&source, &iso).unwrap();
            let [root, p, g, src] = [dir, prefix.as_path(), game.as_path(), source.as_path()]
                .map(|path| CString::new(path.to_str().unwrap()).unwrap());
            let mut out = ptr::dangling_mut();
            // SAFETY: Inputs are live NUL-terminated strings or null, outputs are independent.
            unsafe {
                assert_eq!(
                    umeshu_host_prefix_discover_saves_with_game_json(
                        root.as_ptr(),
                        c"prefix".as_ptr(),
                        g.as_ptr(),
                        &mut out
                    ),
                    0
                );
                let value: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
                assert_eq!(
                    value["ok"],
                    serde_json::json!([game.canonicalize().unwrap().join("Save")])
                );
                assert_eq!(
                    umeshu_host_prefix_discover_saves_with_game_json(
                        root.as_ptr(),
                        c"prefix".as_ptr(),
                        ptr::null(),
                        &mut out
                    ),
                    -1
                );
                assert!(take_c_string(out).contains("error"));
                assert_eq!(
                    umeshu_host_mount_disc_image_json(p.as_ptr(), src.as_ptr(), ptr::null_mut()),
                    -1
                );
                assert_eq!(
                    umeshu_host_mount_disc_image_json(p.as_ptr(), c"\xff".as_ptr(), &mut out),
                    -1
                );
                assert!(take_c_string(out).contains("error"));
                assert_eq!(
                    umeshu_host_mount_disc_image_json(p.as_ptr(), g.as_ptr(), &mut out),
                    -3
                );
                assert!(take_c_string(out).contains("error"));
                assert_eq!(
                    umeshu_host_mount_disc_image_json(p.as_ptr(), src.as_ptr(), &mut out),
                    0
                );
                assert_eq!(take_c_string(out), r#"{"ok":"D:"}"#);
                assert!(prefix.join("dosdevices/d:").is_dir());
                let guard = prefix_store::lock_prefix(&prefix).unwrap();
                assert_eq!(umeshu_host_unmount_prefix_discs(p.as_ptr(), &mut out), -3);
                assert!(!take_c_string(out).is_empty());
                drop(guard);
                assert_eq!(umeshu_host_unmount_prefix_discs(p.as_ptr(), &mut out), 0);
                assert!(out.is_null());
                assert!(!prefix.join("dosdevices/d:").is_symlink());
                assert_eq!(
                    umeshu_host_unmount_prefix_discs(p.as_ptr(), ptr::null_mut()),
                    0
                );
                assert_eq!(umeshu_host_unmount_prefix_discs(ptr::null(), &mut out), -1);
                assert!(!take_c_string(out).is_empty());
            }
            assert_eq!(std::fs::read(source).unwrap(), iso);
        });
    }

    #[test]
    fn c_prefix_store_lifecycle_and_sanitization() {
        with_game_dir(|dir| {
            let root = dir.join("prefixes");
            let root_c = CString::new(root.to_str().unwrap()).unwrap();
            let raw_id_c = CString::new("../my game/1.0!").unwrap();
            let empty_id_c = CString::new("").unwrap();

            // SAFETY: 所有输入指针有效，输出指针独立可写。
            unsafe {
                // Null out_json / invalid args -> -1
                assert_eq!(
                    umeshu_host_prefix_resolve_dir_json(
                        root_c.as_ptr(),
                        raw_id_c.as_ptr(),
                        ptr::null_mut()
                    ),
                    -1
                );
                let mut out = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_resolve_dir_json(ptr::null(), raw_id_c.as_ptr(), &mut out),
                    -1
                );
                assert!(take_c_string(out).contains("error"));

                // Resolve sanitized dir (both arbitrary string and empty -> "default")
                let mut out = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_resolve_dir_json(
                        root_c.as_ptr(),
                        raw_id_c.as_ptr(),
                        &mut out
                    ),
                    0
                );
                let val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
                let resolved = Path::new(val["ok"].as_str().unwrap());
                assert_eq!(resolved.file_name().unwrap(), "..mygame1.0");

                let mut out = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_resolve_dir_json(
                        root_c.as_ptr(),
                        empty_id_c.as_ptr(),
                        &mut out
                    ),
                    0
                );
                let val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
                assert_eq!(
                    Path::new(val["ok"].as_str().unwrap()).file_name().unwrap(),
                    "default"
                );

                // Empty store: list -> [], get -> null, discover_saves -> []
                let mut out = ptr::dangling_mut();
                assert_eq!(umeshu_host_prefix_list_json(root_c.as_ptr(), &mut out), 0);
                let val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
                assert_eq!(val["ok"].as_array().unwrap().len(), 0);

                let mut out = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_get_json(root_c.as_ptr(), raw_id_c.as_ptr(), &mut out),
                    0
                );
                let val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
                assert!(val["ok"].is_null());

                let mut out = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_discover_saves_json(
                        root_c.as_ptr(),
                        raw_id_c.as_ptr(),
                        &mut out
                    ),
                    0
                );
                let val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
                assert_eq!(val["ok"].as_array().unwrap().len(), 0);

                // Reset creates the sanitized prefix directory
                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_reset(root_c.as_ptr(), raw_id_c.as_ptr(), &mut err),
                    0
                );
                assert!(err.is_null());

                // Populate prefix + an unsafe-named sibling directory that must be filtered out
                let pdir = root.join("..mygame1.0");
                let user = pdir.join("drive_c/users/wine");
                std::fs::create_dir_all(user.join("Saved Games")).unwrap();
                std::fs::create_dir_all(user.join("AppData/LocalLow")).unwrap();
                std::fs::write(pdir.join("system.reg"), b"reg").unwrap();
                std::fs::write(pdir.join(".umeshu-prefix-v2"), b"2\n").unwrap();
                std::fs::create_dir_all(root.join("unsafe dir name")).unwrap();

                // List returns only safe-named prefixes
                let mut out = ptr::dangling_mut();
                assert_eq!(umeshu_host_prefix_list_json(root_c.as_ptr(), &mut out), 0);
                let val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
                let list = val["ok"].as_array().unwrap();
                assert_eq!(list.len(), 1);
                assert_eq!(list[0]["prefix_id"], "..mygame1.0");
                assert_eq!(list[0]["initialized"], true);

                // Get returns populated PrefixInfo
                let mut out = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_get_json(root_c.as_ptr(), raw_id_c.as_ptr(), &mut out),
                    0
                );
                let val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
                assert_eq!(val["ok"]["prefix_id"], "..mygame1.0");
                assert_eq!(val["ok"]["size_bytes"], 5);

                // Discover saves finds both save directories
                let mut out = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_discover_saves_json(
                        root_c.as_ptr(),
                        raw_id_c.as_ptr(),
                        &mut out
                    ),
                    0
                );
                let val: serde_json::Value = serde_json::from_str(&take_c_string(out)).unwrap();
                assert_eq!(val["ok"].as_array().unwrap().len(), 2);

                // Reset empties the prefix
                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_reset(root_c.as_ptr(), raw_id_c.as_ptr(), &mut err),
                    0
                );
                assert!(err.is_null());
                assert!(!pdir.join("system.reg").exists());

                // Locked prefix blocks delete -> -3
                let guard = prefix_store::lock_prefix(&pdir).unwrap();
                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_delete(root_c.as_ptr(), raw_id_c.as_ptr(), &mut err),
                    -3
                );
                assert!(take_c_string(err).contains("locked"));
                drop(guard);

                // Delete succeeds after unlock
                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_delete(root_c.as_ptr(), raw_id_c.as_ptr(), &mut err),
                    0
                );
                assert!(err.is_null());
                assert!(!pdir.exists());

                // Invalid args on delete/reset/list/get/discover -> -1
                assert_eq!(
                    umeshu_host_prefix_delete(ptr::null(), raw_id_c.as_ptr(), ptr::null_mut()),
                    -1
                );
                assert_eq!(
                    umeshu_host_prefix_reset(root_c.as_ptr(), ptr::null(), ptr::null_mut()),
                    -1
                );
                assert_eq!(umeshu_host_prefix_list_json(root_c.as_ptr(), ptr::null_mut()), -1);
                assert_eq!(
                    umeshu_host_prefix_get_json(
                        root_c.as_ptr(),
                        raw_id_c.as_ptr(),
                        ptr::null_mut()
                    ),
                    -1
                );
                assert_eq!(
                    umeshu_host_prefix_discover_saves_json(
                        root_c.as_ptr(),
                        raw_id_c.as_ptr(),
                        ptr::null_mut()
                    ),
                    -1
                );
            }
        });
    }

    #[test]
    fn c_prefix_ops_clone_links_strip_stage_planned_and_live_fps() {
        with_game_dir(|dir| {
            let template = dir.join("template");
            let wine = dir.join("wine");
            let prefix = dir.join("prefix");

            // Prepare template with binaries to strip plus non-binary config & registry hive
            let tpl_sys32 = template.join("drive_c/windows/system32");
            std::fs::create_dir_all(&tpl_sys32).unwrap();
            std::fs::write(tpl_sys32.join("old.dll"), b"dll").unwrap();
            std::fs::write(tpl_sys32.join("keep.ini"), b"keep").unwrap();
            std::fs::write(template.join("system.reg"), b"WINE REGISTRY Version 2\n").unwrap();

            // Prepare Wine runtime files
            let aarch64 = wine.join("lib/wine/aarch64-windows");
            let i386 = wine.join("lib/wine/i386-windows");
            std::fs::create_dir_all(&aarch64).unwrap();
            std::fs::create_dir_all(&i386).unwrap();
            std::fs::write(aarch64.join("kernel32.dll"), b"k64").unwrap();
            std::fs::write(i386.join("kernel32.dll"), b"k32").unwrap();

            let tpl_sys32_c = CString::new(tpl_sys32.to_str().unwrap()).unwrap();
            let template_c = CString::new(template.to_str().unwrap()).unwrap();
            let wine_c = CString::new(wine.to_str().unwrap()).unwrap();
            let prefix_c = CString::new(prefix.to_str().unwrap()).unwrap();

            // SAFETY: 所有输入指针有效，输出指针可写或为空。
            unsafe {
                // strip_template_binaries
                assert_eq!(
                    umeshu_host_prefix_strip_template_binaries(ptr::null(), ptr::null_mut()),
                    -1
                );
                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_strip_template_binaries(tpl_sys32_c.as_ptr(), &mut err),
                    0
                );
                assert!(err.is_null());
                assert!(!tpl_sys32.join("old.dll").exists());
                assert!(tpl_sys32.join("keep.ini").is_file());

                assert_eq!(
                    umeshu_host_prefix_valid_template(ptr::null(), ptr::null()),
                    0
                );
                assert_eq!(
                    umeshu_host_prefix_valid_template(template_c.as_ptr(), ptr::null()),
                    0
                );
                for name in ["system.reg", "user.reg", "userdef.reg"] {
                    std::fs::write(
                        template.join(name),
                        b"WINE REGISTRY Version 2\n\n#arch=win64\n",
                    )
                    .unwrap();
                }
                assert_eq!(
                    umeshu_host_prefix_valid_template(template_c.as_ptr(), ptr::null()),
                    1
                );
                std::fs::write(
                    template.join("template.json"),
                    br#"{"schema_version":1,"arch":"arm64","wow64":true,"platform":"android"}"#,
                )
                .unwrap();
                assert_eq!(
                    umeshu_host_prefix_valid_template(template_c.as_ptr(), c"android".as_ptr()),
                    1
                );
                assert_eq!(
                    umeshu_host_prefix_valid_template(template_c.as_ptr(), c"macos".as_ptr()),
                    0
                );

                // clone_template
                assert_eq!(
                    umeshu_host_prefix_clone_template(
                        ptr::null(),
                        prefix_c.as_ptr(),
                        wine_c.as_ptr(),
                        ptr::null_mut()
                    ),
                    -1
                );
                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_clone_template(
                        template_c.as_ptr(),
                        prefix_c.as_ptr(),
                        wine_c.as_ptr(),
                        &mut err
                    ),
                    0
                );
                assert!(err.is_null());
                assert!(prefix.join("drive_c/windows/system32/keep.ini").is_file());
                assert!(
                    prefix
                        .join("drive_c/windows/system32/kernel32.dll")
                        .exists()
                );
                assert_eq!(
                    std::fs::read_to_string(prefix.join(".update-timestamp")).unwrap(),
                    "disable\n"
                );

                let server = wine.join("server");
                let server_c = CString::new(server.to_str().unwrap()).unwrap();
                let kernel = prefix.join("drive_c/windows/system32/kernel32.dll");
                assert!(!kernel.is_symlink());
                std::fs::remove_file(&kernel).unwrap();
                assert_eq!(
                    umeshu_host_prefix_install_runtime(
                        template_c.as_ptr(),
                        prefix_c.as_ptr(),
                        wine_c.as_ptr(),
                        ptr::null(),
                        ptr::null_mut()
                    ),
                    -1
                );
                std::fs::write(&server, crate::prefix_links::MODULE_LINKS_FEATURE).unwrap();
                assert_eq!(
                    umeshu_host_prefix_install_runtime(
                        template_c.as_ptr(),
                        prefix_c.as_ptr(),
                        wine_c.as_ptr(),
                        server_c.as_ptr(),
                        &mut err
                    ),
                    0
                );
                assert!(kernel.is_symlink());
                std::fs::write(&server, b"unprotected").unwrap();
                assert_eq!(
                    umeshu_host_prefix_install_runtime(
                        ptr::null(),
                        prefix_c.as_ptr(),
                        wine_c.as_ptr(),
                        server_c.as_ptr(),
                        &mut err
                    ),
                    0
                );
                assert!(!kernel.is_symlink());

                // sync_runtime_links & disable_auto_update
                std::fs::write(aarch64.join("user32.dll"), b"u64").unwrap();
                assert_eq!(
                    umeshu_host_prefix_sync_runtime_links(
                        prefix_c.as_ptr(),
                        ptr::null(),
                        ptr::null_mut()
                    ),
                    -1
                );
                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_sync_runtime_links(
                        prefix_c.as_ptr(),
                        wine_c.as_ptr(),
                        &mut err
                    ),
                    0
                );
                assert!(err.is_null());
                assert!(prefix.join("drive_c/windows/system32/user32.dll").exists());

                assert_eq!(
                    umeshu_host_prefix_disable_auto_update(c"".as_ptr(), ptr::null_mut()),
                    -1
                );
                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_disable_auto_update(prefix_c.as_ptr(), &mut err),
                    0
                );
                assert!(err.is_null());

                // stage_file (Copy = 0, SymlinkOrCopy = 1, invalid mode = 2)
                let src_file = dir.join("custom.dll");
                std::fs::write(&src_file, b"DLLDATA").unwrap();
                let src_c = CString::new(src_file.to_str().unwrap()).unwrap();
                let dst_copy_c = CString::new("drive_c/windows/syswow64/custom.dll").unwrap();
                let dst_link_c = CString::new("drive_c/windows/Fonts/umeshu_game_0.ttf").unwrap();
                let bad_target_c = CString::new("../escape.dll").unwrap();

                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_stage_file(
                        prefix_c.as_ptr(),
                        src_c.as_ptr(),
                        dst_copy_c.as_ptr(),
                        2,
                        0,
                        &mut err
                    ),
                    -1
                );
                assert!(take_c_string(err).contains("invalid stage mode"));

                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_stage_file(
                        prefix_c.as_ptr(),
                        src_c.as_ptr(),
                        bad_target_c.as_ptr(),
                        0,
                        0,
                        &mut err
                    ),
                    -3
                );
                assert!(!take_c_string(err).is_empty());

                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_stage_file(
                        prefix_c.as_ptr(),
                        src_c.as_ptr(),
                        dst_copy_c.as_ptr(),
                        0,
                        0,
                        &mut err
                    ),
                    0
                );
                assert!(err.is_null());
                let copied = prefix.join("drive_c/windows/syswow64/custom.dll");
                assert!(!std::fs::symlink_metadata(&copied).unwrap().is_symlink());
                assert_eq!(std::fs::read(&copied).unwrap(), b"DLLDATA");

                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_stage_file(
                        prefix_c.as_ptr(),
                        src_c.as_ptr(),
                        dst_link_c.as_ptr(),
                        1,
                        1,
                        &mut err
                    ),
                    0
                );
                assert!(err.is_null());
                let linked = prefix.join("drive_c/windows/Fonts/umeshu_game_0.ttf");
                assert_eq!(std::fs::read_link(&linked).unwrap(), src_file);

                // prepare_planned_files_json
                let mut plan = sample_launch_plan();
                plan.prefix_env_paths
                    .insert("CACHE_DIR".to_string(), "cache/dxvk".to_string());
                plan.write_files.push(umeshu_launch::WriteFile {
                    target_in_prefix: "cfg/custom.ini".to_string(),
                    contents: "hello=1\n".to_string(),
                    overwrite: true,
                });
                let plan_c = CString::new(serde_json::to_string(&plan).unwrap()).unwrap();
                let bad_json = CString::new("{bad").unwrap();

                assert_eq!(
                    umeshu_host_prefix_prepare_planned_files_json(
                        ptr::null(),
                        plan_c.as_ptr(),
                        ptr::null_mut()
                    ),
                    -1
                );
                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_prepare_planned_files_json(
                        prefix_c.as_ptr(),
                        bad_json.as_ptr(),
                        &mut err
                    ),
                    -2
                );
                assert!(take_c_string(err).contains("plan_json"));

                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_prepare_planned_files_json(
                        prefix_c.as_ptr(),
                        plan_c.as_ptr(),
                        &mut err
                    ),
                    0
                );
                assert!(err.is_null());
                assert!(prefix.join("cache/dxvk").is_dir());
                assert_eq!(
                    std::fs::read_to_string(prefix.join("cfg/custom.ini")).unwrap(),
                    "hello=1\n"
                );
                // Stale umeshu_game_0.ttf (not referenced in plan.stage_files) was cleaned up
                assert!(std::fs::symlink_metadata(&linked).is_err());

                // update_live_fps_json: unsupported plan -> -4
                let mut unsupported_plan = sample_launch_plan();
                unsupported_plan.live_controls.supports_live_fps = false;
                unsupported_plan.live_controls.target_fps_file = None;
                let unsupported_c =
                    CString::new(serde_json::to_string(&unsupported_plan).unwrap()).unwrap();

                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_update_live_fps_json(
                        prefix_c.as_ptr(),
                        unsupported_c.as_ptr(),
                        60,
                        &mut err
                    ),
                    -4
                );
                assert!(!take_c_string(err).is_empty());

                // Bad JSON -> -2, null -> -1
                let mut err = ptr::dangling_mut();
                assert_eq!(
                    umeshu_host_prefix_update_live_fps_json(
                        prefix_c.as_ptr(),
                        bad_json.as_ptr(),
                        60,
                        &mut err
                    ),
                    -2
                );
                assert!(take_c_string(err).contains("plan_json"));
                assert_eq!(
                    umeshu_host_prefix_update_live_fps_json(
                        ptr::null(),
                        unsupported_c.as_ptr(),
                        60,
                        ptr::null_mut()
                    ),
                    -1
                );

                // Supported plan: negative/0 -> 0, 5 -> 15, 60 -> 60, 240 -> 120
                let mut live_plan = sample_launch_plan();
                live_plan.live_controls.supports_live_fps = true;
                live_plan.live_controls.target_fps_file = Some("controls/fps".to_string());
                let live_c = CString::new(serde_json::to_string(&live_plan).unwrap()).unwrap();
                let fps_file = prefix.join("controls/fps");

                for (input_fps, expected) in [(-5, "0\n"), (0, "0\n"), (5, "15\n"), (60, "60\n"), (240, "120\n")] {
                    let mut err = ptr::dangling_mut();
                    assert_eq!(
                        umeshu_host_prefix_update_live_fps_json(
                            prefix_c.as_ptr(),
                            live_c.as_ptr(),
                            input_fps,
                            &mut err
                        ),
                        0
                    );
                    assert!(err.is_null());
                    assert_eq!(std::fs::read_to_string(&fps_file).unwrap(), expected);
                }
            }
        });
    }
}
