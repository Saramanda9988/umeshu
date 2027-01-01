//! Optional, independently versioned Unix datagrams. No graphics handshake is needed.

use super::WirePod;

/// Environment key set only when a session receiver is listening.
pub const SOCKET_ENV: &str = "UMESHU_DIAGNOSTIC_SOCKET";
/// Little-endian UMDG magic.
pub const MAGIC: u32 = 0x4744_4d55;
/// Diagnostic record layout version.
pub const VERSION: u16 = 1;
/// Wine server marked the process as a system process.
pub const SYSTEM_PROCESS: u32 = 1;
/// A bounded field exceeded the available space.
pub const TRUNCATED: u32 = 2;
/// Graphics status carries VkResult bits in place of HRESULT.
pub const VK_RESULT: u32 = 4;
/// The audio metrics status field contains the number of ring underruns.
pub const AUDIO_UNDERRUNS: u32 = 8;
/// Guest 32-bit address space uses a high-address 4 GiB window (`window` vs `identity`).
pub const GUEST_WINDOW: u32 = 16;
/// `KUSER_SHARED_DATA` native view uses a relocated mapping (`relocated` vs `fixed`).
pub const GUEST_RELOCATED: u32 = 32;
/// Guest architecture is confirmed as 32-bit.
pub const GUEST_32: u32 = 64;
/// Guest architecture is confirmed as 64-bit.
pub const GUEST_64: u32 = 128;
/// Bitmask of all guest layout mode and architecture flags.
pub const GUEST_FLAGS_MASK: u32 = GUEST_WINDOW | GUEST_RELOCATED | GUEST_32 | GUEST_64;

/// `Kind::GuestLayout` detail value emitted as early as possible after experimental mode is requested.
pub const GUEST_LAYOUT_REQUESTED: &str = "requested";
/// `Kind::GuestLayout` detail value emitted after the active guest layout is published.
pub const GUEST_LAYOUT_ACTIVE: &str = "active";

/// Known single ASCII failure stage identifiers carried in `Record::detail` for
/// [`Kind::GuestAddressSpaceUnavailable`].
pub const GUEST_FAILURE_STAGES: [&str; 12] = [
    "shared_reserve",
    "shared_remap",
    "guest_config",
    "guest_window_reserve",
    "guest_window_alias",
    "guest_abi",
    "guest_page_protection",
    "guest_thread_abi",
    "guest_window_unsupported",
    "guest_fex_abi",
    "guest_bridge_unsupported",
    "guest_address_range",
];

/// Discriminants are raw integers on the wire so unknown values remain safe to decode.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(u16)]
pub enum Kind {
    /// Wine process initialization completed.
    ProcessStarted = 1,
    /// Wine server observed the last thread exit.
    ProcessExited = 2,
    /// A required imported module failed to load.
    DllLoadFailed = 3,
    /// The initial executable or its dependency graph failed to initialize.
    LoaderInitFailed = 4,
    /// Executed a missing export stub.
    MissingExportCalled = 5,
    /// The exception was not handled and the process is terminating.
    UnhandledException = 6,
    /// Fail-fast termination.
    FailFast = 7,
    /// Translator forced assertion.
    FexAssert = 8,
    /// Translator terminated at an unimplemented function.
    FexUnimplemented = 9,
    /// A standard error message box was displayed.
    ErrorDialog = 10,
    /// Android audio output failed.
    AAudioFailed = 11,
    /// macOS audio output failed.
    CoreAudioFailed = 12,
    /// No video or audio decoder accepted this format.
    MediaDecoderFailed = 13,
    /// Graphics initialization failed.
    GraphicsFailed = 14,
    /// A graphics presentation failed.
    PresentFailed = 15,
    /// Wine could not configure or map the required guest address space.
    GuestAddressSpaceUnavailable = 16,
    /// First visible top-level client window of a process.
    WindowShown = 17,
    /// Per-process totals. Address counts non-silent channel samples, status reports underruns.
    AudioMetrics = 18,
    /// Guest address-space layout state (`requested` or `active`).
    GuestLayout = 19,
}

impl Kind {
    /// Interpret a known discriminant without casting untrusted bytes to an enum.
    pub fn from_raw(value: u16) -> Option<Self> {
        use Kind::*;
        [
            ProcessStarted,
            ProcessExited,
            DllLoadFailed,
            LoaderInitFailed,
            MissingExportCalled,
            UnhandledException,
            FailFast,
            FexAssert,
            FexUnimplemented,
            ErrorDialog,
            AAudioFailed,
            CoreAudioFailed,
            MediaDecoderFailed,
            GraphicsFailed,
            PresentFailed,
            GuestAddressSpaceUnavailable,
            WindowShown,
            AudioMetrics,
            GuestLayout,
        ]
        .into_iter()
        .find(|kind| *kind as u16 == value)
    }
}

/// One 256-byte, pointer-free datagram from a Wine process or wineserver.
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Record {
    /// Must equal [MAGIC].
    pub magic: u32,
    /// Must equal [VERSION].
    pub version: u16,
    /// Raw [Kind].
    pub kind: u16,
    /// Unix process identifier of the affected program.
    pub pid: u32,
    /// Wine process identifier.
    pub guest_pid: u32,
    /// Wine thread identifier.
    pub guest_tid: u32,
    /// Parent process identifier in Wine.
    pub parent_guest_pid: u32,
    /// Original status bits, including every bit of a Windows exit code, or host page size in
    /// bytes for [Kind::GuestLayout].
    pub status: u32,
    /// Bit flags such as [SYSTEM_PROCESS], [TRUNCATED], [VK_RESULT], [AUDIO_UNDERRUNS], and
    /// `GUEST_*` layout flags.
    pub flags: u32,
    /// Guest instruction or fault address (never a real host base), a cumulative sample count for
    /// [Kind::AudioMetrics], or `0` for [Kind::GuestLayout].
    pub address: u64,
    /// Module basename in UTF-8.
    pub module: [u8; 96],
    /// Related module, symbol, or fixed ASCII operation/stage/state identifier in UTF-8.
    pub detail: [u8; 120],
}

const _: () = {
    assert!(size_of::<Record>() == 256);
    assert!(core::mem::offset_of!(Record, magic) == 0);
    assert!(core::mem::offset_of!(Record, version) == 4);
    assert!(core::mem::offset_of!(Record, kind) == 6);
    assert!(core::mem::offset_of!(Record, pid) == 8);
    assert!(core::mem::offset_of!(Record, guest_pid) == 12);
    assert!(core::mem::offset_of!(Record, guest_tid) == 16);
    assert!(core::mem::offset_of!(Record, parent_guest_pid) == 20);
    assert!(core::mem::offset_of!(Record, status) == 24);
    assert!(core::mem::offset_of!(Record, flags) == 28);
    assert!(core::mem::offset_of!(Record, address) == 32);
    assert!(core::mem::offset_of!(Record, module) == 40);
    assert!(core::mem::offset_of!(Record, detail) == 136);
};
// SAFETY: fixed-width integers and byte arrays only, all bit patterns valid,
// with all 256 bytes accounted for by the fields.
unsafe impl WirePod for Record {}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn kind_from_raw_and_guest_constants_match_contract() {
        assert_eq!(Kind::from_raw(0), None);
        for raw in 1..=19 {
            let kind = Kind::from_raw(raw).expect("known kind");
            assert_eq!(kind as u16, raw);
        }
        assert_eq!(Kind::from_raw(20), None);
        assert_eq!(Kind::GuestAddressSpaceUnavailable as u16, 16);
        assert_eq!(Kind::GuestLayout as u16, 19);

        let flags = [
            SYSTEM_PROCESS,
            TRUNCATED,
            VK_RESULT,
            AUDIO_UNDERRUNS,
            GUEST_WINDOW,
            GUEST_RELOCATED,
            GUEST_32,
            GUEST_64,
        ];
        let mut combined = 0u32;
        for (bit, flag) in flags.into_iter().enumerate() {
            assert_eq!(flag, 1u32 << bit);
            assert_eq!(combined & flag, 0);
            combined |= flag;
        }
        assert_eq!(GUEST_FLAGS_MASK, 16 | 32 | 64 | 128);
        assert_eq!(GUEST_LAYOUT_REQUESTED, "requested");
        assert_eq!(GUEST_LAYOUT_ACTIVE, "active");

        let header = include_str!("../include/umeshu_diagnostic.h");
        for stage in GUEST_FAILURE_STAGES {
            assert!(header.contains(stage), "Missing diagnostic stage {stage}");
            assert!(!stage.is_empty());
            assert!(stage.len() < 120);
            assert!(
                stage
                    .bytes()
                    .all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_')
            );
        }
    }
}
