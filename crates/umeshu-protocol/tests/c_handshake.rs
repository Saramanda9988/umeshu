//! Decode v2 packets written with the public C header and reproduce their bytes in Rust.
#![cfg(any(target_os = "linux", target_os = "macos"))]

use std::{path::Path, process::Command};
use umeshu_protocol::{
    BufferRegisterPayload, ClientRole, DirtyRect, FEATURE_PRESENT_PACER, FramePresentPayload,
    HandshakeAckPayload, HandshakePayload, InputEventKind, InputEventPayload, LifecycleCmdPayload,
    LifecycleCommand, MAX_MESSAGE_SIZE, MouseButton, PacketHeader, Payload, ProducerSwitchPayload,
    SURFACE_FLAG_USE_TURNIP, SurfaceAckPayload, SurfaceAckState, SurfaceBackend,
    SurfaceDeliveredPayload, SurfaceDeliveryMode, SurfaceReleasePayload, SurfaceReleaseReason,
    WindowGeometryPayload, WindowState, decode_header, decode_payload, encode_message,
};

#[track_caller]
fn check_packet<P: Payload + PartialEq + std::fmt::Debug>(
    stream: &mut &[u8],
    expected: P,
    fds: u16,
) {
    let (header, kind) = decode_header(stream).expect("valid C packet header");
    assert_eq!(kind, P::KIND);
    assert_eq!(header.attached_fds, fds);
    assert_eq!(header.payload_len as usize, size_of::<P>());
    let (packet, rest) = stream.split_at(PacketHeader::SIZE + size_of::<P>());
    let decoded = decode_payload::<P>(packet).unwrap();
    assert_eq!(decoded, expected);
    let mut encoded = [0; MAX_MESSAGE_SIZE];
    let len = encode_message(&decoded, fds, &mut encoded).unwrap();
    assert_eq!(&encoded[..len], packet);
    *stream = rest;
}

#[test]
fn host_decodes_c_client_handshake_and_surface_packets() {
    let root = Path::new(env!("CARGO_MANIFEST_DIR"));
    let temp = Command::new("mktemp")
        .args(["-d"])
        .output()
        .expect("create scratch directory");
    assert!(temp.status.success());
    let dir = Path::new(std::str::from_utf8(&temp.stdout).unwrap().trim());
    let exe = dir.join("handshake");
    let compiler = Command::new("cc")
        .args(["-std=c11", "-Wall", "-Wextra", "-Werror", "-I"])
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

    let mut stream = sample.stdout.as_slice();
    check_packet(
        &mut stream,
        HandshakePayload {
            pid: 0x12345678,
            client_role: ClientRole::WineAndroidDrv as u32,
        },
        0,
    );
    check_packet(
        &mut stream,
        HandshakeAckPayload {
            display_width: 1920,
            display_height: 1080,
            max_refresh_mhz: 120000,
            feature_flags: FEATURE_PRESENT_PACER,
        },
        0,
    );
    let window_id = 0x1234_5678_9abc_def0;
    check_packet(
        &mut stream,
        BufferRegisterPayload {
            window_id,
            slot_index: 3,
            generation: 9,
            width: 800,
            height: 600,
            stride_pixels: 832,
            ahb_format: 1,
        },
        1,
    );
    let mut frame = FramePresentPayload::full_frame(
        window_id,
        3,
        9,
        800,
        600,
        SurfaceBackend::GdiWindowSurface,
        0xfedc_ba98_7654_3210,
    );
    frame.push_dirty_rect(DirtyRect::new(4, 8, 12, 16));
    frame.push_dirty_rect(DirtyRect::new(301, 207, 33, 51));
    check_packet(&mut stream, frame, 0);
    check_packet(
        &mut stream,
        WindowGeometryPayload {
            window_id,
            client_x: -14,
            client_y: 27,
            width: 800,
            height: 600,
            state: WindowState::Resized as u32,
            reserved: 0,
        },
        0,
    );
    check_packet(
        &mut stream,
        InputEventPayload {
            window_id,
            x: 317,
            y: 123,
            code: MouseButton::Right as u32,
            value: 0,
            kind: InputEventKind::MouseDown as u8,
            reserved: [0; 7],
        },
        0,
    );
    check_packet(
        &mut stream,
        InputEventPayload {
            window_id: 0,
            x: 0,
            y: 0,
            code: 0x20,
            value: 1,
            kind: InputEventKind::KeyDown as u8,
            reserved: [0; 7],
        },
        0,
    );
    check_packet(
        &mut stream,
        InputEventPayload {
            window_id: 1,
            x: 0,
            y: 0,
            code: 0x3042,
            value: 1,
            kind: InputEventKind::UnicodeChar as u8,
            reserved: [0; 7],
        },
        0,
    );
    check_packet(
        &mut stream,
        LifecycleCmdPayload {
            command: LifecycleCommand::PrepareBackground as u32,
            epoch: 17,
        },
        0,
    );
    check_packet(
        &mut stream,
        SurfaceDeliveredPayload {
            window_id: 1,
            surface_generation: 3,
            width: 1920,
            height: 1080,
            producer: SurfaceBackend::VulkanSwapchain as u32,
            delivery_mode: SurfaceDeliveryMode::BinderAParcel as u32,
            flags: SURFACE_FLAG_USE_TURNIP,
        },
        0,
    );
    check_packet(
        &mut stream,
        SurfaceReleasePayload {
            window_id: 1,
            surface_generation: 3,
            reason: SurfaceReleaseReason::ProducerSwitch as u32,
        },
        0,
    );
    check_packet(
        &mut stream,
        SurfaceAckPayload {
            window_id: 1,
            frame_number: 77,
            surface_generation: 3,
            state: SurfaceAckState::FramePresented as u32,
            producer: SurfaceBackend::GdiWindowSurface as u32,
            renderer_pid: 4321,
            active_tile: 5,
            status_code: 0,
        },
        0,
    );
    check_packet(
        &mut stream,
        ProducerSwitchPayload {
            window_id: 1,
            surface_generation: 4,
            target_producer: SurfaceBackend::GdiWindowSurface as u32,
            flags: 0,
            reserved: 0,
        },
        0,
    );
    assert!(stream.is_empty());
}
