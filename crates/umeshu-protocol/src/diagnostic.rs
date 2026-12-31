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
    /// Wine could not map KUSER_SHARED_DATA at its Windows address.
    GuestAddressSpaceUnavailable = 16,
    /// First visible top-level client window of a process.
    WindowShown = 17,
    /// Per-process totals. Address counts non-silent channel samples, status reports underruns.
    AudioMetrics = 18,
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
    /// Original status bits, including every bit of a Windows exit code.
    pub status: u32,
    /// [SYSTEM_PROCESS] and [TRUNCATED].
    pub flags: u32,
    /// Guest instruction address, or a cumulative sample count for [Kind::AudioMetrics].
    pub address: u64,
    /// Module basename in UTF-8.
    pub module: [u8; 96],
    /// Related module, symbol, or fixed operation name in UTF-8.
    pub detail: [u8; 120],
}

const _: () = assert!(size_of::<Record>() == 256);
// SAFETY: fixed-width integers and byte arrays only, all bit patterns valid,
// with all 256 bytes accounted for by the fields.
unsafe impl WirePod for Record {}
