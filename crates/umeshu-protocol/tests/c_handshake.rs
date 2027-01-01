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
    use umeshu_protocol::{WirePod, diagnostic::*};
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
    // The producer must also work before a display handshake and with Wine logging disabled.
    let socket_path = dir.join("diag");
    let receiver = std::os::unix::net::UnixDatagram::bind(&socket_path).unwrap();
    receiver
        .set_read_timeout(Some(std::time::Duration::from_secs(2)))
        .unwrap();
    let status = Command::new(&exe)
        .arg("--diagnostic")
        .env(SOCKET_ENV, &socket_path)
        .env("WINEDEBUG", "-all")
        .status()
        .unwrap();
    assert!(status.success());
    let mut buf = [0; size_of::<Record>() + 1];
    let n = receiver.recv(&mut buf).unwrap();
    let event = Record::from_wire_bytes(&buf[..n]).unwrap();
    assert_eq!(event.magic, MAGIC);
    assert_eq!(event.version, VERSION);
    assert_eq!(event.kind, Kind::PresentFailed as u16);
    assert_eq!(event.flags, VK_RESULT);
    assert_eq!(event.status as i32, -4);
    assert_ne!(event.pid, 0);
    assert!(event.detail.starts_with(b"vkQueuePresentKHR\0"));
    assert!(
        Command::new(&exe)
            .arg("--diagnostic")
            .env_remove(SOCKET_ENV)
            .status()
            .unwrap()
            .success()
    );
    assert!(
        Command::new(&exe)
            .arg("--diagnostic-guest")
            .env(SOCKET_ENV, &socket_path)
            .env("WINEDEBUG", "-all")
            .status()
            .unwrap()
            .success()
    );
    let n = receiver.recv(&mut buf).unwrap();
    let guest_req = Record::from_wire_bytes(&buf[..n]).unwrap();
    assert_eq!(guest_req.magic, MAGIC);
    assert_eq!(guest_req.version, VERSION);
    assert_eq!(guest_req.kind, Kind::GuestLayout as u16);
    assert_eq!(guest_req.status, 16384);
    assert_eq!(guest_req.flags, GUEST_WINDOW | GUEST_RELOCATED);
    assert_eq!(guest_req.address, 0);
    assert!(guest_req.module.starts_with(b"ntdll\0"));
    assert!(guest_req.detail.starts_with(b"requested\0"));
    let n = receiver.recv(&mut buf).unwrap();
    let guest_fail = Record::from_wire_bytes(&buf[..n]).unwrap();
    assert_eq!(guest_fail.kind, Kind::GuestAddressSpaceUnavailable as u16);
    assert_eq!(guest_fail.status, 0xc000_0017);
    assert_eq!(guest_fail.address, 0x7ffe_0000);
    assert!(guest_fail.module.starts_with(b"ntdll\0"));
    assert!(guest_fail.detail.starts_with(b"guest_window_alias\0"));
    let n = receiver.recv(&mut buf).unwrap();
    let range = Record::from_wire_bytes(&buf[..n]).unwrap();
    assert_eq!(range.kind, Kind::GuestAddressSpaceUnavailable as u16);
    assert_eq!(range.status, 0xc000_0141);
    assert_eq!(range.address, 0);
    assert!(range.detail.starts_with(b"guest_address_range\0"));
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
    let (bytes, rest) = stream.split_at(size_of::<Record>());
    let event = Record::from_wire_bytes(bytes).unwrap();
    let mut expected = Record {
        magic: MAGIC,
        version: VERSION,
        kind: Kind::UnhandledException as u16,
        pid: 1,
        guest_pid: 2,
        guest_tid: 3,
        parent_guest_pid: 4,
        status: 0xc0000005,
        flags: TRUNCATED,
        address: 0xfedcba9876543210,
        module: [0; 96],
        detail: [0; 120],
    };
    expected.module[..8].copy_from_slice(b"game.exe");
    expected.detail[..4].copy_from_slice(b"read");
    assert_eq!(event, expected);
    assert_eq!(bytes, expected.as_wire_bytes());

    let (guest_bytes, rest) = rest.split_at(size_of::<Record>());
    let guest_event = Record::from_wire_bytes(guest_bytes).unwrap();
    let mut expected_guest = Record {
        magic: MAGIC,
        version: VERSION,
        kind: Kind::GuestLayout as u16,
        pid: 10,
        guest_pid: 20,
        guest_tid: 30,
        parent_guest_pid: 40,
        status: 16384,
        flags: GUEST_WINDOW | GUEST_RELOCATED | GUEST_32,
        address: 0,
        module: [0; 96],
        detail: [0; 120],
    };
    expected_guest.module[..5].copy_from_slice(b"ntdll");
    expected_guest.detail[..6].copy_from_slice(b"active");
    assert_eq!(guest_event, expected_guest);
    assert_eq!(guest_bytes, expected_guest.as_wire_bytes());

    let (kinds, flags) = rest.split_at(38);
    assert_eq!(kinds.len(), 38);
    for (i, chunk) in kinds.chunks_exact(2).enumerate() {
        let value = u16::from_le_bytes(chunk.try_into().unwrap());
        assert_eq!(value as usize, i + 1);
        assert_eq!(Kind::from_raw(value).unwrap() as u16, value);
    }
    let expected_flags = [
        SYSTEM_PROCESS,
        TRUNCATED,
        VK_RESULT,
        AUDIO_UNDERRUNS,
        GUEST_WINDOW,
        GUEST_RELOCATED,
        GUEST_32,
        GUEST_64,
    ];
    assert_eq!(flags.len(), expected_flags.len() * 4);
    for (chunk, expected_flag) in flags.chunks_exact(4).zip(expected_flags) {
        assert_eq!(u32::from_le_bytes(chunk.try_into().unwrap()), expected_flag);
    }
    let fork = root.join("../../upstream/wine");
    if fork.join("configure.ac").exists() {
        for (file, mirror) in [
            ("umeshu_diagnostic.h", "include/wine"),
            ("umeshu_diagnostic_unix.h", "include/wine"),
            ("umeshu_protocol.h", "dlls/wineandroid.drv"),
        ] {
            assert_eq!(
                std::fs::read(fork.join(mirror).join(file)).unwrap(),
                std::fs::read(root.join("include").join(file)).unwrap(),
                "Wine header {file} differs from the canonical protocol definition"
            );
        }
    }
}

#[test]
fn host_decodes_cpp_diagnostic_records_and_constants() {
    use umeshu_protocol::{WirePod, diagnostic::*};
    let root = Path::new(env!("CARGO_MANIFEST_DIR"));
    let temp = Command::new("mktemp")
        .args(["-d"])
        .output()
        .expect("create scratch directory");
    assert!(temp.status.success());
    let dir = Path::new(std::str::from_utf8(&temp.stdout).unwrap().trim());
    let exe = dir.join("diagnostic_cpp");
    let compiler = Command::new("c++")
        .args(["-std=c++17", "-Wall", "-Wextra", "-Werror", "-I"])
        .arg(root.join("include"))
        .arg(root.join("tests/diagnostic_cpp.cpp"))
        .arg("-o")
        .arg(&exe)
        .output()
        .expect("run host C++ compiler");
    assert!(
        compiler.status.success(),
        "{}",
        String::from_utf8_lossy(&compiler.stderr)
    );

    let socket_path = dir.join("diag_cpp");
    let receiver = std::os::unix::net::UnixDatagram::bind(&socket_path).unwrap();
    receiver
        .set_read_timeout(Some(std::time::Duration::from_secs(2)))
        .unwrap();
    assert!(
        Command::new(&exe)
            .arg("--diagnostic-guest")
            .env(SOCKET_ENV, &socket_path)
            .env("WINEDEBUG", "-all")
            .status()
            .unwrap()
            .success()
    );
    let mut buf = [0; size_of::<Record>() + 1];
    let n = receiver.recv(&mut buf).unwrap();
    let active64 = Record::from_wire_bytes(&buf[..n]).unwrap();
    assert_eq!(active64.magic, MAGIC);
    assert_eq!(active64.version, VERSION);
    assert_eq!(active64.kind, Kind::GuestLayout as u16);
    assert_eq!(active64.status, 16384);
    assert_eq!(active64.flags, GUEST_RELOCATED | GUEST_64);
    assert_eq!(active64.address, 0);
    assert!(active64.module.starts_with(b"ntdll\0"));
    assert!(active64.detail.starts_with(b"active\0"));

    let n = receiver.recv(&mut buf).unwrap();
    let fail = Record::from_wire_bytes(&buf[..n]).unwrap();
    assert_eq!(fail.kind, Kind::GuestAddressSpaceUnavailable as u16);
    assert_eq!(fail.status, 0xc000_0017);
    assert_eq!(fail.address, 0x7ffe_0000);
    assert!(fail.module.starts_with(b"ntdll\0"));
    assert!(fail.detail.starts_with(b"shared_reserve\0"));

    let sample = Command::new(&exe).output().expect("run C++ client");
    std::fs::remove_dir_all(dir).unwrap();
    assert!(sample.status.success());

    let stream = sample.stdout.as_slice();
    let (req_bytes, rest) = stream.split_at(size_of::<Record>());
    let mut expected_req = Record {
        magic: MAGIC,
        version: VERSION,
        kind: Kind::GuestLayout as u16,
        pid: 11,
        guest_pid: 22,
        guest_tid: 33,
        parent_guest_pid: 44,
        status: 16384,
        flags: GUEST_WINDOW | GUEST_RELOCATED,
        address: 0,
        module: [0; 96],
        detail: [0; 120],
    };
    expected_req.module[..5].copy_from_slice(b"ntdll");
    expected_req.detail[..9].copy_from_slice(b"requested");
    assert_eq!(Record::from_wire_bytes(req_bytes).unwrap(), expected_req);
    assert_eq!(req_bytes, expected_req.as_wire_bytes());

    let (fail_bytes, rest) = rest.split_at(size_of::<Record>());
    let mut expected_fail = Record {
        magic: MAGIC,
        version: VERSION,
        kind: Kind::GuestAddressSpaceUnavailable as u16,
        pid: 11,
        guest_pid: 22,
        guest_tid: 33,
        parent_guest_pid: 44,
        status: 0xc000_0017,
        flags: 0,
        address: 0x7ffe_0000,
        module: [0; 96],
        detail: [0; 120],
    };
    expected_fail.module[..5].copy_from_slice(b"ntdll");
    expected_fail.detail[..14].copy_from_slice(b"shared_reserve");
    assert_eq!(Record::from_wire_bytes(fail_bytes).unwrap(), expected_fail);
    assert_eq!(fail_bytes, expected_fail.as_wire_bytes());

    let (kinds, flags) = rest.split_at(38);
    assert_eq!(kinds.len(), 38);
    for (i, chunk) in kinds.chunks_exact(2).enumerate() {
        let value = u16::from_le_bytes(chunk.try_into().unwrap());
        assert_eq!(value as usize, i + 1);
        assert_eq!(Kind::from_raw(value).unwrap() as u16, value);
    }
    let expected_flags = [
        SYSTEM_PROCESS,
        TRUNCATED,
        VK_RESULT,
        AUDIO_UNDERRUNS,
        GUEST_WINDOW,
        GUEST_RELOCATED,
        GUEST_32,
        GUEST_64,
    ];
    assert_eq!(flags.len(), expected_flags.len() * 4);
    for (chunk, expected_flag) in flags.chunks_exact(4).zip(expected_flags) {
        assert_eq!(u32::from_le_bytes(chunk.try_into().unwrap()), expected_flag);
    }
}
