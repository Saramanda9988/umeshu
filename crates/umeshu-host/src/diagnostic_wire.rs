//! Receive runtime diagnostics before the graphics driver connects, including
//! processes that never create a window. No dependency on Wine debug channels.

use serde_json::{Value, json};
use std::{
    fs::{self, DirBuilder},
    hash::{BuildHasher, RandomState},
    io,
    os::unix::{fs::DirBuilderExt, net::UnixDatagram},
    path::{Path, PathBuf},
    sync::{
        Arc, Mutex,
        atomic::{AtomicBool, Ordering},
    },
    thread::{self, JoinHandle},
    time::{Duration, Instant},
};
use umeshu_protocol::{
    WirePod,
    diagnostic::{self as wire, Kind, Record},
};

const LIMIT: usize = 128;
const GUEST_32_LIMIT: u64 = 0x1_0000_0000;
const KUSER_SHARED_DATA_ADDR: u64 = 0x7FFE_0000;

fn text(bytes: &[u8]) -> String {
    let end = bytes.iter().position(|b| *b == 0).unwrap_or(bytes.len());
    String::from_utf8_lossy(&bytes[..end])
        .rsplit(['/', '\\'])
        .next()
        .unwrap_or_default()
        .chars()
        .filter(|ch| !ch.is_control())
        .collect()
}

fn raw_text(bytes: &[u8]) -> Option<&str> {
    let end = bytes.iter().position(|b| *b == 0).unwrap_or(bytes.len());
    std::str::from_utf8(&bytes[..end]).ok()
}

fn guest_failure_stage_message(stage: &str) -> Option<&'static str> {
    match stage {
        "shared_reserve" => {
            Some("Wine could not reserve KUSER_SHARED_DATA at the required Windows address")
        }
        "shared_remap" => Some("Wine could not remap KUSER_SHARED_DATA to the shared section"),
        "guest_config" => Some("Invalid or unsupported guest address-space configuration"),
        "guest_window_reserve" => Some("Wine could not reserve the 32-bit guest address window"),
        "guest_window_alias" => {
            Some("Wine could not map the shared data alias inside the 32-bit guest window")
        }
        "guest_abi" => Some("Guest address-space layout ABI validation failed"),
        "guest_page_protection" => {
            Some("Host page protection could not enforce guest page permissions")
        }
        "guest_thread_abi" => {
            Some("Guest thread ABI or TEB layout requirements could not be satisfied")
        }
        "guest_window_unsupported" => {
            Some("32-bit guest address window mode is unsupported in this environment")
        }
        "guest_fex_abi" => Some("FEX guest address-space layout ABI check failed"),
        "guest_address_range" => Some("Wine could not encode the address in the guest window"),
        "guest_bridge_unsupported" => {
            Some("Native bridge does not support the active guest address-space mode")
        }
        _ => None,
    }
}

fn is_safe_stage_identifier(value: &str) -> bool {
    !value.is_empty()
        && value
            .bytes()
            .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_')
        && value.bytes().any(|b| b.is_ascii_lowercase())
        && !value.contains("0x")
}

fn guest_failure_address_allowed(stage: Option<&str>, flags: u32, address: u64) -> bool {
    // An unsuccessful reverse translation has no guest address to publish.
    if stage == Some("guest_address_range") {
        return false;
    }
    if address < GUEST_32_LIMIT {
        return true;
    }
    // Never leak 32-bit window bases (4 GiB-aligned), aliased K (B + K), or
    // >= 4 GiB host addresses from 32-bit/window/shared/config/ABI stages.
    if flags & (wire::GUEST_32 | wire::GUEST_WINDOW) != 0 {
        return false;
    }
    let low32 = address & (GUEST_32_LIMIT - 1);
    if low32 == 0 || low32 == KUSER_SHARED_DATA_ADDR {
        return false;
    }
    matches!(
        stage,
        Some("guest_page_protection" | "guest_thread_abi" | "guest_bridge_unsupported")
    )
}

fn append_guest_layout_flags(flags: u32, details: &mut serde_json::Map<String, Value>) {
    let is_32 = flags & wire::GUEST_32 != 0;
    let is_64 = flags & wire::GUEST_64 != 0;
    let guest_arch = match (is_32, is_64) {
        (true, false) => "x86",
        (false, true) => "x64",
        _ => "unknown",
    };
    details.insert("guest_arch".into(), guest_arch.into());
    // Pure 64-bit processes omit the 32-bit mapping mode field.
    if !is_64 {
        let guest32_mode = if flags & wire::GUEST_WINDOW != 0 {
            "window"
        } else {
            "identity"
        };
        details.insert("guest32_mode".into(), guest32_mode.into());
    }
    let shared_data_mode = if flags & wire::GUEST_RELOCATED != 0 {
        "relocated"
    } else {
        "fixed"
    };
    details.insert("shared_data_mode".into(), shared_data_mode.into());
}

fn describe(record: &Record, kind: Kind, seq: u64) -> Value {
    use Kind::*;
    let graphics = if record.flags & wire::VK_RESULT != 0 {
        "vk_result"
    } else {
        "hresult"
    };
    let (phase, source, severity, code, domain, message) = match kind {
        ProcessStarted => (
            "guest_load",
            "wineserver",
            "info",
            "process_started",
            "win32",
            "Windows process initialized",
        ),
        AudioMetrics => unreachable!("audio totals are aggregated separately"),
        WindowShown => (
            "guest_run",
            "wineserver",
            "info",
            "window_shown",
            "win32",
            "Windows process displayed its first top-level window",
        ),
        ProcessExited => (
            "guest_exit",
            "wineserver",
            "info",
            "process_exited",
            "exit_code",
            "Windows process exited",
        ),
        DllLoadFailed if record.status == 0xc0000135 => (
            "guest_load",
            "wine.loader",
            "error",
            "dll_not_found",
            "ntstatus",
            "A required DLL could not be found",
        ),
        DllLoadFailed => (
            "guest_load",
            "wine.loader",
            "error",
            "dll_load_failed",
            "ntstatus",
            "A required DLL failed to load",
        ),
        GuestAddressSpaceUnavailable => (
            "guest_load",
            "wine.virtual",
            "fatal",
            "guest_address_space_unavailable",
            "ntstatus",
            "Wine could not map KUSER_SHARED_DATA at the required Windows address",
        ),
        GuestLayout => (
            "guest_load",
            "wine.virtual",
            "info",
            "guest_layout",
            "host_page_size",
            "Guest address-space layout reported",
        ),
        LoaderInitFailed => (
            "guest_load",
            "wine.loader",
            "fatal",
            "loader_init_failed",
            "ntstatus",
            "Wine could not initialize the program",
        ),
        MissingExportCalled => (
            "guest_run",
            "wine.loader",
            "error",
            "missing_export_called",
            "ntstatus",
            "The program called a missing function",
        ),
        UnhandledException => (
            "guest_run",
            "wine.seh",
            "fatal",
            "unhandled_exception",
            "ntstatus",
            "An unhandled Windows exception terminated the process",
        ),
        FailFast => (
            "guest_run",
            "wine.seh",
            "fatal",
            "fail_fast",
            "ntstatus",
            "Windows fail-fast termination",
        ),
        FexAssert => (
            "guest_run",
            "fex",
            "fatal",
            "fex_assert",
            "exit_code",
            "FEX terminated after a forced assertion",
        ),
        FexUnimplemented => (
            "guest_run",
            "fex",
            "fatal",
            "fex_unimplemented",
            "exit_code",
            "FEX terminated at an unimplemented function",
        ),
        ErrorDialog => (
            "guest_run",
            "wine.user32",
            "warning",
            "error_dialog",
            "message_box_style",
            "The program displayed a Windows error dialog",
        ),
        AAudioFailed => (
            "audio",
            "wine.aaudio",
            "error",
            "audio_device_failed",
            "aaudio",
            "Android audio output failed",
        ),
        CoreAudioFailed => (
            "audio",
            "wine.coreaudio",
            "error",
            "audio_device_failed",
            "osstatus",
            "Core Audio output failed",
        ),
        MediaDecoderFailed => (
            "media",
            "wine.media",
            "error",
            "media_decoder_failed",
            "ntstatus",
            "No decoder accepted the media format",
        ),
        GraphicsFailed => (
            "graphics",
            "graphics",
            "error",
            "graphics_failed",
            graphics,
            "Graphics initialization failed",
        ),
        PresentFailed => (
            "graphics",
            "graphics",
            "error",
            "present_failed",
            graphics,
            "Frame presentation failed",
        ),
    };
    let mut result = json!({
        "seq":seq, "phase":phase, "source":source, "severity":severity, "code":code,
        "native_code":{"domain":domain, "value":format!("0x{:08X}", record.status)},
        "pid":record.pid, "guest_pid":record.guest_pid, "guest_tid":record.guest_tid,
        "parent_guest_pid":record.parent_guest_pid, "system_process":record.flags & wire::SYSTEM_PROCESS != 0,
        "message":message
    });
    if record.module[0] != 0 {
        result["module"] = text(&record.module).into();
    }
    match kind {
        GuestLayout => {
            let mut details = serde_json::Map::new();
            let state = match raw_text(&record.detail) {
                Some(wire::GUEST_LAYOUT_REQUESTED) => wire::GUEST_LAYOUT_REQUESTED,
                Some(wire::GUEST_LAYOUT_ACTIVE) => wire::GUEST_LAYOUT_ACTIVE,
                _ => "unknown",
            };
            result["message"] = match state {
                wire::GUEST_LAYOUT_REQUESTED => "Guest address-space layout requested",
                wire::GUEST_LAYOUT_ACTIVE => "Guest address-space layout activated",
                _ => "Guest address-space layout reported",
            }
            .into();
            if state != "unknown" {
                result["detail"] = state.into();
            }
            details.insert("state".into(), state.into());
            append_guest_layout_flags(record.flags, &mut details);
            if record.status != 0 {
                details.insert("host_page_size".into(), record.status.into());
            }
            // Real host bases are never exposed on guest layout diagnostics.
            if record.address != 0 {
                details.insert("address_redacted".into(), true.into());
            }
            result["details"] = Value::Object(details);
        }
        GuestAddressSpaceUnavailable => {
            let mut details = serde_json::Map::new();
            let raw_detail = raw_text(&record.detail);
            let stage = match raw_detail {
                Some("") => None,
                Some(s)
                    if guest_failure_stage_message(s).is_some() || is_safe_stage_identifier(s) =>
                {
                    Some(s)
                }
                _ => {
                    details.insert("stage".into(), "unknown".into());
                    None
                }
            };
            if let Some(stage_name) = stage {
                result["detail"] = stage_name.into();
                details.insert("stage".into(), stage_name.into());
                result["message"] = guest_failure_stage_message(stage_name)
                    .unwrap_or("Wine could not configure the required guest address space")
                    .into();
            } else if raw_detail != Some("") {
                result["message"] =
                    "Wine could not configure the required guest address space".into();
            }
            if record.flags & wire::GUEST_FLAGS_MASK != 0 {
                append_guest_layout_flags(record.flags, &mut details);
            }
            if record.address != 0 {
                if guest_failure_address_allowed(stage, record.flags, record.address) {
                    let formatted = format!("0x{:016X}", record.address);
                    result["address"] = formatted.clone().into();
                    details.insert("guest_address".into(), formatted.into());
                } else {
                    details.insert("address_redacted".into(), true.into());
                }
            }
            if !details.is_empty() {
                result["details"] = Value::Object(details);
            }
        }
        _ => {
            if record.detail[0] != 0 {
                result["detail"] = text(&record.detail).into();
            }
            if record.address != 0 {
                result["address"] = format!("0x{:016X}", record.address).into();
            }
        }
    }
    if record.flags & wire::TRUNCATED != 0 {
        result["truncated"] = true.into();
    }
    if kind == ProcessExited {
        result["exit_code"] = record.status.into();
    }
    result
}

#[derive(Default)]
struct Events {
    records: Vec<(u64, Kind, Record, u64)>,
    audio: std::collections::BTreeMap<u32, (u64, Option<u32>)>,
    received: u64,
    dropped: u64,
}

fn priority(record: &Record, kind: Kind) -> u8 {
    match kind {
        Kind::UnhandledException
        | Kind::FailFast
        | Kind::GuestAddressSpaceUnavailable
        | Kind::LoaderInitFailed
        | Kind::FexAssert
        | Kind::FexUnimplemented => 4,
        Kind::DllLoadFailed | Kind::MissingExportCalled => 3,
        Kind::ProcessExited if record.status != 0 && record.flags & wire::SYSTEM_PROCESS == 0 => 3,
        Kind::ProcessStarted | Kind::ProcessExited => 1,
        _ => 2,
    }
}

impl Events {
    fn push(&mut self, bytes: &[u8], elapsed_ms: u64) {
        let parsed = Record::from_wire_bytes(bytes)
            .ok()
            .filter(|r| r.magic == wire::MAGIC && r.version == wire::VERSION)
            .and_then(|r| Kind::from_raw(r.kind).map(|kind| (r, kind)));
        let Some((record, kind)) = parsed else {
            self.dropped += 1;
            return;
        };
        if kind == Kind::AudioMetrics {
            if record.pid == 0
                || (self.audio.len() >= LIMIT && !self.audio.contains_key(&record.pid))
            {
                self.dropped += 1;
                return;
            }
            // Reports are cumulative. Late or duplicate packets cannot inflate the total.
            let total = self.audio.entry(record.pid).or_default();
            total.0 = total.0.max(record.address);
            if record.flags & wire::AUDIO_UNDERRUNS != 0 {
                total.1 = Some(total.1.unwrap_or_default().max(record.status));
            }
            return;
        }
        self.received += 1;
        if self.records.len() == LIMIT {
            self.dropped += 1;
            // Keep the first terminal cause even under repeated failures.
            let rank = priority(&record, kind);
            let lowest = self
                .records
                .iter()
                .enumerate()
                .min_by_key(|(_, (_, k, r, _))| priority(r, *k));
            if let Some((index, (_, k, r, _))) = lowest {
                if priority(r, *k) > rank || priority(r, *k) == 4 {
                    return;
                }
                self.records.remove(index);
            }
        }
        self.records.push((self.received, kind, record, elapsed_ms));
    }
}

/// Owns a private Unix datagram socket and drains events independently of rendering.
pub struct DiagnosticReceiver {
    path: PathBuf,
    events: Arc<Mutex<Events>>,
    stop: Arc<AtomicBool>,
    worker: Option<JoinHandle<()>>,
}

impl DiagnosticReceiver {
    /// Create an owner-only session directory inside the given short, existing directory.
    pub fn bind(directory: &Path) -> io::Result<Self> {
        let nonce = RandomState::new().hash_one(std::process::id()) & 0xffff_ffff_ffff;
        let session = std::path::absolute(directory)?.join(format!("d-{nonce:012x}"));
        DirBuilder::new().mode(0o700).create(&session)?;
        let mut receiver = Self {
            path: session.join("s"),
            events: Arc::default(),
            stop: Arc::default(),
            worker: None,
        };
        let socket = UnixDatagram::bind(&receiver.path)?;
        socket.set_read_timeout(Some(Duration::from_millis(50)))?;
        let events = receiver.events.clone();
        let start = Instant::now();
        let stop = receiver.stop.clone();
        receiver.worker = Some(
            thread::Builder::new()
                .name("umeshu-diagnostics".into())
                .spawn(move || {
                    // One extra byte also rejects oversized datagrams truncated by recv.
                    let mut bytes = [0; size_of::<Record>() + 1];
                    let mut draining = false;
                    let mut remaining = 1024;
                    loop {
                        if stop.load(Ordering::Acquire) && !draining {
                            draining = true;
                            if socket.set_nonblocking(true).is_err() {
                                break;
                            }
                        }
                        if draining {
                            if remaining == 0 {
                                break;
                            }
                            remaining -= 1;
                        }
                        match socket.recv(&mut bytes) {
                            Ok(n) => events
                                .lock()
                                .unwrap_or_else(|e| e.into_inner())
                                .push(&bytes[..n], start.elapsed().as_millis() as u64),
                            Err(e) if e.kind() == io::ErrorKind::Interrupted => continue,
                            Err(e)
                                if matches!(
                                    e.kind(),
                                    io::ErrorKind::WouldBlock | io::ErrorKind::TimedOut
                                ) =>
                            {
                                if draining {
                                    break;
                                }
                            }
                            Err(_) => {
                                events.lock().unwrap_or_else(|e| e.into_inner()).dropped += 1;
                                break;
                            }
                        }
                    }
                })?,
        );
        Ok(receiver)
    }

    /// Pass this value to the game and its private wineserver via UMESHU_DIAGNOSTIC_SOCKET.
    pub fn path(&self) -> &Path {
        &self.path
    }

    /// A bounded, ordered snapshot. Sequence numbers persist across snapshots.
    pub fn snapshot(&self) -> Value {
        let (records, dropped, audio) = {
            let events = self.events.lock().unwrap_or_else(|e| e.into_inner());
            (events.records.clone(), events.dropped, events.audio.clone())
        };
        let events: Vec<_> = records
            .iter()
            .map(|(seq, k, r, ms)| {
                let mut json = describe(r, *k, *seq);
                json["elapsed_ms"] = (*ms).into();
                json
            })
            .collect();
        let mut result = json!({"events":events,"dropped_count":dropped});
        if !audio.is_empty() {
            result["audio_samples"] = audio
                .values()
                .fold(0u64, |n, v| n.saturating_add(v.0))
                .into();
            if let Some(count) = audio
                .values()
                .try_fold(0u64, |n, v| Some(n + u64::from(v.1?)))
            {
                result["audio_underruns"] = count.into();
            }
        }
        result
    }

    fn stop_worker(&mut self) {
        self.stop.store(true, Ordering::Release);
        if let Some(worker) = self.worker.take()
            && worker.join().is_err()
        {
            self.events
                .lock()
                .unwrap_or_else(|e| e.into_inner())
                .dropped += 1;
        }
    }

    /// Drain pending datagrams once producers have exited, then release session resources.
    pub fn finish(mut self) -> Value {
        self.stop_worker();
        self.snapshot()
    }
}

impl Drop for DiagnosticReceiver {
    fn drop(&mut self) {
        self.stop_worker();
        let _ = fs::remove_file(&self.path);
        if let Some(directory) = self.path.parent() {
            let _ = fs::remove_dir(directory);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::PermissionsExt;

    fn sample(kind: Kind, status: u32) -> Record {
        Record {
            magic: wire::MAGIC,
            version: wire::VERSION,
            kind: kind as u16,
            pid: 101,
            guest_pid: 202,
            guest_tid: 303,
            parent_guest_pid: 404,
            status,
            flags: 0,
            address: 0,
            module: [0; 96],
            detail: [0; 120],
        }
    }

    #[test]
    fn receive_terminal_event_before_graphics_and_drain_child_exit() {
        let receiver = DiagnosticReceiver::bind(&std::env::temp_dir()).unwrap();
        let dir = receiver.path().parent().unwrap().to_owned();
        assert_eq!(dir.metadata().unwrap().permissions().mode() & 0o777, 0o700);
        let send = UnixDatagram::unbound().unwrap();
        let mut event = sample(Kind::DllLoadFailed, 0xc0000135);
        event.module[..16].copy_from_slice(b"C:\\games\\abc.dll");
        send.send_to(event.as_wire_bytes(), receiver.path())
            .unwrap();
        for _ in 0..100 {
            if receiver.snapshot()["events"][0]["seq"] == 1 {
                break;
            }
            thread::sleep(Duration::from_millis(5));
        }
        assert_eq!(receiver.snapshot()["events"][0]["code"], "dll_not_found");
        send.send_to(&[0; 257], receiver.path()).unwrap();
        event.version += 1;
        send.send_to(event.as_wire_bytes(), receiver.path())
            .unwrap();
        send.send_to(
            sample(Kind::ProcessExited, 0x81234567).as_wire_bytes(),
            receiver.path(),
        )
        .unwrap();
        let report = receiver.finish();
        assert_eq!(report["dropped_count"], 2);
        assert_eq!(report["events"][0]["module"], "abc.dll");
        assert_eq!(report["events"][1]["seq"], 2);
        assert_eq!(report["events"][1]["parent_guest_pid"], 404);
        assert_eq!(report["events"][1]["exit_code"], 0x81234567u32);
        assert!(!dir.exists());
    }

    #[test]
    fn audio_totals_do_not_count_as_diagnostics_or_treat_missing_data_as_silence() {
        let receiver = DiagnosticReceiver::bind(&std::env::temp_dir()).unwrap();
        assert!(receiver.snapshot().get("audio_samples").is_none());
        let mut record = sample(Kind::AudioMetrics, 0);
        let push = |event: &Record| {
            receiver
                .events
                .lock()
                .unwrap()
                .push(event.as_wire_bytes(), 0)
        };
        push(&record);
        assert_eq!(receiver.snapshot()["audio_samples"], 0);
        assert!(receiver.snapshot().get("audio_underruns").is_none());
        record.flags = wire::AUDIO_UNDERRUNS;
        record.address = 1024;
        record.status = 3;
        push(&record);
        push(&record);
        record.address = 128;
        push(&record);
        record.pid += 1;
        record.status = 1;
        push(&record);
        let result = receiver.finish();
        assert_eq!(result["audio_samples"], 1152);
        assert_eq!(result["audio_underruns"], 4);
        assert_eq!(result["events"], json!([]));
    }

    #[test]
    fn bounded_storage_preserves_terminal_event_under_repeated_warnings() {
        let mut events = Events::default();
        events.push(
            sample(Kind::UnhandledException, 0xc0000005).as_wire_bytes(),
            0,
        );
        for _ in 0..LIMIT + 10 {
            events.push(sample(Kind::ErrorDialog, 16).as_wire_bytes(), 1);
        }
        assert_eq!(events.dropped, 11);
        assert_eq!(events.records.len(), LIMIT);
        assert_eq!(events.records[0].1, Kind::UnhandledException);
        let mut record = sample(Kind::PresentFailed, (-4i32) as u32);
        record.flags |= wire::VK_RESULT;
        let event = describe(&record, Kind::PresentFailed, 1);
        assert_eq!(event["native_code"]["domain"], "vk_result");
        assert_eq!(event["native_code"]["value"], "0xFFFFFFFC");
    }

    fn copy_field<const N: usize>(dst: &mut [u8; N], text: &str) {
        let bytes = text.as_bytes();
        dst[..bytes.len()].copy_from_slice(bytes);
    }

    #[test]
    fn guest_address_space_unavailable_preserves_legacy_and_decodes_all_stages() {
        let mut legacy = sample(Kind::GuestAddressSpaceUnavailable, 0xc000_0017);
        legacy.address = KUSER_SHARED_DATA_ADDR;
        let decoded = describe(&legacy, Kind::GuestAddressSpaceUnavailable, 1);
        assert_eq!(decoded["code"], "guest_address_space_unavailable");
        assert_eq!(decoded["severity"], "fatal");
        assert_eq!(decoded["phase"], "guest_load");
        assert_eq!(decoded["source"], "wine.virtual");
        assert_eq!(decoded["native_code"]["domain"], "ntstatus");
        assert_eq!(decoded["native_code"]["value"], "0xC0000017");
        assert_eq!(
            decoded["message"],
            "Wine could not map KUSER_SHARED_DATA at the required Windows address"
        );
        assert_eq!(decoded["address"], "0x000000007FFE0000");
        assert!(decoded.get("module").is_none());
        assert!(decoded.get("detail").is_none());
        assert_eq!(decoded["details"]["guest_address"], "0x000000007FFE0000");
        assert!(decoded["details"].get("stage").is_none());

        for (index, stage) in wire::GUEST_FAILURE_STAGES.iter().enumerate() {
            let mut record = sample(Kind::GuestAddressSpaceUnavailable, 0xc000_0017);
            copy_field(&mut record.module, "ntdll");
            copy_field(&mut record.detail, stage);
            record.address = KUSER_SHARED_DATA_ADDR;
            let event = describe(
                &record,
                Kind::GuestAddressSpaceUnavailable,
                index as u64 + 1,
            );
            assert_eq!(event["code"], "guest_address_space_unavailable");
            assert_eq!(event["severity"], "fatal");
            assert_eq!(event["module"], "ntdll");
            assert_eq!(event["detail"], *stage);
            assert_eq!(event["details"]["stage"], *stage);
            if *stage == "guest_address_range" {
                assert!(event.get("address").is_none());
                assert_eq!(event["details"]["address_redacted"], true);
            } else {
                assert_eq!(event["address"], "0x000000007FFE0000");
                assert_eq!(event["details"]["guest_address"], "0x000000007FFE0000");
            }
            assert_ne!(
                event["message"], "Wine could not configure the required guest address space",
                "stage {stage} should have a dedicated message"
            );
        }
    }

    #[test]
    fn guest_layout_decodes_requested_and_active_modes_and_masks_real_bases() {
        let receiver = DiagnosticReceiver::bind(&std::env::temp_dir()).unwrap();
        let send = UnixDatagram::unbound().unwrap();

        let mut requested = sample(Kind::GuestLayout, 16384);
        requested.flags = wire::GUEST_WINDOW | wire::GUEST_RELOCATED;
        copy_field(&mut requested.module, "ntdll");
        copy_field(&mut requested.detail, wire::GUEST_LAYOUT_REQUESTED);
        send.send_to(requested.as_wire_bytes(), receiver.path())
            .unwrap();

        let mut active32 = sample(Kind::GuestLayout, 4096);
        active32.flags = wire::GUEST_WINDOW | wire::GUEST_32;
        copy_field(&mut active32.module, "ntdll");
        copy_field(&mut active32.detail, wire::GUEST_LAYOUT_ACTIVE);
        send.send_to(active32.as_wire_bytes(), receiver.path())
            .unwrap();

        let mut active64 = sample(Kind::GuestLayout, 16384);
        active64.flags = wire::GUEST_RELOCATED | wire::GUEST_64;
        active64.address = 0x0000_0010_0000_0000;
        copy_field(&mut active64.module, "ntdll");
        copy_field(&mut active64.detail, wire::GUEST_LAYOUT_ACTIVE);
        send.send_to(active64.as_wire_bytes(), receiver.path())
            .unwrap();

        for _ in 0..100 {
            if receiver.snapshot()["events"]
                .as_array()
                .is_some_and(|items| items.len() == 3)
            {
                break;
            }
            thread::sleep(Duration::from_millis(5));
        }

        let wire_report = receiver.finish();
        let serialized = wire_report.to_string();
        assert!(!serialized.contains("1000000000"));

        let ev0 = &wire_report["events"][0];
        assert_eq!(ev0["code"], "guest_layout");
        assert_eq!(ev0["severity"], "info");
        assert_eq!(ev0["module"], "ntdll");
        assert_eq!(ev0["detail"], "requested");
        assert!(ev0.get("address").is_none());
        assert_eq!(
            ev0["details"],
            json!({
                "state": "requested",
                "guest_arch": "unknown",
                "guest32_mode": "window",
                "shared_data_mode": "relocated",
                "host_page_size": 16384
            })
        );

        let ev1 = &wire_report["events"][1];
        assert_eq!(
            ev1["details"],
            json!({
                "state": "active",
                "guest_arch": "x86",
                "guest32_mode": "window",
                "shared_data_mode": "fixed",
                "host_page_size": 4096
            })
        );

        let ev2 = &wire_report["events"][2];
        assert!(ev2.get("address").is_none());
        assert_eq!(
            ev2["details"],
            json!({
                "state": "active",
                "guest_arch": "x64",
                "shared_data_mode": "relocated",
                "host_page_size": 16384,
                "address_redacted": true
            })
        );
        assert!(ev2["details"].get("guest32_mode").is_none());

        let summarized =
            crate::diagnostics::summarize(wire_report, &json!({"pid": 101, "exit_code": 0}));
        assert!(summarized["primary_id"].is_null());
        assert_eq!(summarized["guest_failure"], false);
        assert_eq!(summarized["events"][0]["details"]["module"], "ntdll");
        assert_eq!(summarized["events"][0]["details"]["state"], "requested");
        assert_eq!(summarized["events"][1]["details"]["guest32_mode"], "window");
        assert!(
            summarized["events"][2]["details"]
                .get("guest32_mode")
                .is_none()
        );
    }

    #[test]
    fn guest_address_range_has_no_encodable_guest_pointer() {
        let mut failure = sample(Kind::GuestAddressSpaceUnavailable, 0xc000_0141);
        copy_field(&mut failure.module, "ntdll");
        copy_field(&mut failure.detail, "guest_address_range");
        for address in [0, 0x1234, 0x0000_0010_0040_1234] {
            failure.address = address;
            let event = describe(&failure, Kind::GuestAddressSpaceUnavailable, 1);
            assert_eq!(event["details"]["stage"], "guest_address_range");
            assert_eq!(event["native_code"]["value"], "0xC0000141");
            assert!(event.get("address").is_none());
            assert!(event["details"].get("guest_address").is_none());
            assert!(!event.to_string().contains("1234"));
            assert_eq!(
                event["details"].get("address_redacted").is_some(),
                address != 0
            );
        }
    }

    #[test]
    fn guest_diagnostics_redact_host_bases_and_untrusted_details() {
        let mut window_fail = sample(Kind::GuestAddressSpaceUnavailable, 0xc000_0017);
        copy_field(&mut window_fail.module, "ntdll");
        copy_field(&mut window_fail.detail, "guest_window_reserve");
        window_fail.address = 0x0000_0010_0000_0000;
        let event = describe(&window_fail, Kind::GuestAddressSpaceUnavailable, 1);
        assert!(event.get("address").is_none());
        assert!(event["details"].get("guest_address").is_none());
        assert_eq!(event["details"]["address_redacted"], true);
        assert!(!event.to_string().contains("1000000000"));

        let mut alias_fail = sample(Kind::GuestAddressSpaceUnavailable, 0xc000_0017);
        copy_field(&mut alias_fail.module, "ntdll");
        copy_field(&mut alias_fail.detail, "guest_window_alias");
        alias_fail.address = 0x0000_0010_7FFE_0000;
        let event = describe(&alias_fail, Kind::GuestAddressSpaceUnavailable, 2);
        assert!(event.get("address").is_none());
        assert_eq!(event["details"]["address_redacted"], true);
        assert!(!event.to_string().contains("107FFE0000"));

        let mut shared_fail = sample(Kind::GuestAddressSpaceUnavailable, 0xc000_0017);
        copy_field(&mut shared_fail.module, "ntdll");
        copy_field(&mut shared_fail.detail, "shared_remap");
        shared_fail.address = 0x0000_7000_1234_0000;
        let event = describe(&shared_fail, Kind::GuestAddressSpaceUnavailable, 3);
        assert!(event.get("address").is_none());
        assert_eq!(event["details"]["address_redacted"], true);

        let mut prot_x64 = sample(Kind::GuestAddressSpaceUnavailable, 0xc000_0005);
        copy_field(&mut prot_x64.module, "ntdll");
        copy_field(&mut prot_x64.detail, "guest_page_protection");
        prot_x64.flags = wire::GUEST_64 | wire::GUEST_RELOCATED;
        prot_x64.address = 0x0000_0001_4000_1000;
        let event = describe(&prot_x64, Kind::GuestAddressSpaceUnavailable, 4);
        assert_eq!(event["address"], "0x0000000140001000");
        assert_eq!(event["details"]["guest_address"], "0x0000000140001000");
        assert_eq!(event["details"]["guest_arch"], "x64");
        assert!(event["details"].get("guest32_mode").is_none());

        let mut prot_x86_leak = sample(Kind::GuestAddressSpaceUnavailable, 0xc000_0005);
        copy_field(&mut prot_x86_leak.module, "ntdll");
        copy_field(&mut prot_x86_leak.detail, "guest_page_protection");
        prot_x86_leak.flags = wire::GUEST_32 | wire::GUEST_WINDOW;
        prot_x86_leak.address = 0x0000_0010_0040_1000;
        let event = describe(&prot_x86_leak, Kind::GuestAddressSpaceUnavailable, 5);
        assert!(event.get("address").is_none());
        assert_eq!(event["details"]["address_redacted"], true);
        assert_eq!(event["details"]["guest_arch"], "x86");
        assert_eq!(event["details"]["guest32_mode"], "window");

        let mut bad_detail = sample(Kind::GuestAddressSpaceUnavailable, 0xc000_0017);
        copy_field(&mut bad_detail.module, "ntdll");
        copy_field(&mut bad_detail.detail, "guest_window_reserve 0x1000000000");
        let event = describe(&bad_detail, Kind::GuestAddressSpaceUnavailable, 6);
        assert!(event.get("detail").is_none());
        assert_eq!(event["details"]["stage"], "unknown");
        assert!(!event.to_string().contains("1000000000"));

        let mut bad_layout_detail = sample(Kind::GuestLayout, 16384);
        bad_layout_detail.flags = wire::GUEST_32 | wire::GUEST_64;
        copy_field(&mut bad_layout_detail.detail, "active base=0x1000000000");
        let event = describe(&bad_layout_detail, Kind::GuestLayout, 7);
        assert!(event.get("detail").is_none());
        assert_eq!(event["details"]["state"], "unknown");
        assert_eq!(event["details"]["guest_arch"], "unknown");
        assert!(event["details"].get("guest32_mode").is_none());
        assert!(!event.to_string().contains("1000000000"));
    }
}
