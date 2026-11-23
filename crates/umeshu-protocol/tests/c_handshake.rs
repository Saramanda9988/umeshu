//! Read handshake and v2 surface lifecycle packets produced by a C client using the shipped header.
#![cfg(any(target_os = "linux", target_os = "macos"))]

use std::{path::Path, process::Command};
use umeshu_protocol::{
    ClientRole, HandshakePayload, MessageKind, PacketHeader, ProducerSwitchPayload,
    SURFACE_FLAG_USE_TURNIP, SurfaceAckPayload, SurfaceAckState, SurfaceBackend,
    SurfaceDeliveredPayload, SurfaceDeliveryMode, SurfaceReleasePayload, SurfaceReleaseReason,
    decode_header, decode_payload,
};

fn split_next_packet(stream: &[u8]) -> (&[u8], &[u8], PacketHeader, MessageKind) {
    let (header, kind) = decode_header(stream).expect("valid packet header");
    let end = PacketHeader::SIZE + header.payload_len as usize;
    (&stream[..end], &stream[end..], header, kind)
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

    let (pkt, rest, header, kind) = split_next_packet(&sample.stdout);
    assert_eq!(kind, MessageKind::Handshake);
    assert_eq!(header.attached_fds, 0);
    let hello = decode_payload::<HandshakePayload>(pkt).unwrap();
    assert_eq!(hello.pid, 0x12345678);
    assert_eq!(hello.client_role, ClientRole::WineAndroidDrv as u32);

    let (pkt, rest, _, kind) = split_next_packet(rest);
    assert_eq!(kind, MessageKind::SurfaceDelivered);
    let delivered = decode_payload::<SurfaceDeliveredPayload>(pkt).unwrap();
    assert_eq!(
        delivered,
        SurfaceDeliveredPayload {
            window_id: 1,
            surface_generation: 3,
            width: 1920,
            height: 1080,
            producer: SurfaceBackend::VulkanSwapchain as u32,
            delivery_mode: SurfaceDeliveryMode::BinderAParcel as u32,
            flags: SURFACE_FLAG_USE_TURNIP,
        }
    );

    let (pkt, rest, _, kind) = split_next_packet(rest);
    assert_eq!(kind, MessageKind::SurfaceRelease);
    let release = decode_payload::<SurfaceReleasePayload>(pkt).unwrap();
    assert_eq!(
        release,
        SurfaceReleasePayload {
            window_id: 1,
            surface_generation: 3,
            reason: SurfaceReleaseReason::ProducerSwitch as u32,
        }
    );

    let (pkt, rest, _, kind) = split_next_packet(rest);
    assert_eq!(kind, MessageKind::SurfaceAck);
    let ack = decode_payload::<SurfaceAckPayload>(pkt).unwrap();
    assert_eq!(
        ack,
        SurfaceAckPayload {
            window_id: 1,
            frame_number: 77,
            surface_generation: 3,
            state: SurfaceAckState::FramePresented as u32,
            producer: SurfaceBackend::GdiWindowSurface as u32,
            renderer_pid: 4321,
            active_tile: 5,
            status_code: 0,
        }
    );

    let (pkt, rest, _, kind) = split_next_packet(rest);
    assert_eq!(kind, MessageKind::ProducerSwitch);
    let sw = decode_payload::<ProducerSwitchPayload>(pkt).unwrap();
    assert_eq!(
        sw,
        ProducerSwitchPayload {
            window_id: 1,
            surface_generation: 4,
            target_producer: SurfaceBackend::GdiWindowSurface as u32,
            flags: 0,
            reserved: 0,
        }
    );
    assert!(rest.is_empty());
}
