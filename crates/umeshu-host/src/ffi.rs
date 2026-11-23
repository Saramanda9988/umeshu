//! 供 C 与 Android 原生调用方使用的宿主会话接口。

use crate::geometry::Size;
use crate::session::{AckDisposition, HostSession};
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
