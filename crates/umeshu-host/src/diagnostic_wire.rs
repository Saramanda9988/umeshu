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
    if record.detail[0] != 0 {
        result["detail"] = text(&record.detail).into();
    }
    if record.address != 0 {
        result["address"] = format!("0x{:016X}", record.address).into();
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
}
