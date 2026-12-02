//! Bitstream framing helpers (`avcC`/`hvcC` -> Annex-B CSD and NAL conversion).

const ANNEX_B_START: [u8; 4] = [0x00, 0x00, 0x00, 0x01];

/// Extracted H.264 `avcC` configuration in Annex-B form for Android `AMediaCodec`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AvcConfig {
    /// NAL length field size in bytes (`1`, `2`, or `4`).
    pub nal_length_size: usize,
    /// Annex-B prefixed SPS units (`csd-0`).
    pub sps_annex_b: Vec<u8>,
    /// Annex-B prefixed PPS units (`csd-1`).
    pub pps_annex_b: Vec<u8>,
}

/// Extracted H.265 `hvcC` configuration in Annex-B form for Android `AMediaCodec`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct HevcConfig {
    /// NAL length field size in bytes (`1`, `2`, or `4`).
    pub nal_length_size: usize,
    /// Annex-B prefixed VPS/SPS/PPS units (`csd-0`).
    pub csd_annex_b: Vec<u8>,
}

/// Return `true` when `data` starts with a 3-byte (`00 00 01`) or 4-byte (`00 00 00 01`) Annex-B start code.
#[must_use]
pub fn starts_with_annex_b(data: &[u8]) -> bool {
    (data.len() >= 4 && data[0] == 0 && data[1] == 0 && data[2] == 0 && data[3] == 1)
        || (data.len() >= 3 && data[0] == 0 && data[1] == 0 && data[2] == 1)
}

/// Parse an ISO BMFF `avcC` (`AVCDecoderConfigurationRecord`) into Annex-B SPS/PPS buffers.
///
/// Returns `None` if `data` is not a valid `avcC` record (for example, raw Annex-B CSD).
#[must_use]
pub fn parse_avcc(data: &[u8]) -> Option<AvcConfig> {
    if data.len() < 7 || data[0] != 1 {
        return None;
    }
    let nal_length_size = usize::from((data[4] & 0x03) + 1);
    if !matches!(nal_length_size, 1 | 2 | 4) {
        return None;
    }
    let num_sps = usize::from(data[5] & 0x1f);
    let mut cursor = 6usize;
    let mut sps_annex_b = Vec::new();
    for _ in 0..num_sps {
        if cursor + 2 > data.len() {
            return None;
        }
        let len = usize::from(u16::from_be_bytes([data[cursor], data[cursor + 1]]));
        cursor += 2;
        if len == 0 || cursor + len > data.len() {
            return None;
        }
        sps_annex_b.extend_from_slice(&ANNEX_B_START);
        sps_annex_b.extend_from_slice(&data[cursor..cursor + len]);
        cursor += len;
    }
    if cursor >= data.len() {
        return None;
    }
    let num_pps = usize::from(data[cursor]);
    cursor += 1;
    let mut pps_annex_b = Vec::new();
    for _ in 0..num_pps {
        if cursor + 2 > data.len() {
            return None;
        }
        let len = usize::from(u16::from_be_bytes([data[cursor], data[cursor + 1]]));
        cursor += 2;
        if len == 0 || cursor + len > data.len() {
            return None;
        }
        pps_annex_b.extend_from_slice(&ANNEX_B_START);
        pps_annex_b.extend_from_slice(&data[cursor..cursor + len]);
        cursor += len;
    }
    if sps_annex_b.is_empty() && pps_annex_b.is_empty() {
        return None;
    }
    Some(AvcConfig {
        nal_length_size,
        sps_annex_b,
        pps_annex_b,
    })
}

/// Parse an ISO BMFF `hvcC` (`HEVCDecoderConfigurationRecord`) into a combined Annex-B `csd-0` buffer.
#[must_use]
pub fn parse_hvcc(data: &[u8]) -> Option<HevcConfig> {
    if data.len() < 23 || data[0] != 1 {
        return None;
    }
    let nal_length_size = usize::from((data[21] & 0x03) + 1);
    if !matches!(nal_length_size, 1 | 2 | 4) {
        return None;
    }
    let num_arrays = usize::from(data[22]);
    let mut cursor = 23usize;
    let mut csd_annex_b = Vec::new();
    for _ in 0..num_arrays {
        if cursor + 3 > data.len() {
            return None;
        }
        let num_nalus = usize::from(u16::from_be_bytes([data[cursor + 1], data[cursor + 2]]));
        cursor += 3;
        for _ in 0..num_nalus {
            if cursor + 2 > data.len() {
                return None;
            }
            let len = usize::from(u16::from_be_bytes([data[cursor], data[cursor + 1]]));
            cursor += 2;
            if len == 0 || cursor + len > data.len() {
                return None;
            }
            csd_annex_b.extend_from_slice(&ANNEX_B_START);
            csd_annex_b.extend_from_slice(&data[cursor..cursor + len]);
            cursor += len;
        }
    }
    if csd_annex_b.is_empty() {
        return None;
    }
    Some(HevcConfig {
        nal_length_size,
        csd_annex_b,
    })
}

/// Convert a length-prefixed AVCC/HVCC packet into Annex-B framing inside `out`.
///
/// If `packet` is already Annex-B framed, copies it verbatim. Returns `false` if the
/// length-prefixed framing is malformed.
pub fn length_prefixed_to_annex_b(
    packet: &[u8],
    nal_length_size: usize,
    out: &mut Vec<u8>,
) -> bool {
    out.clear();
    if packet.is_empty() {
        return true;
    }
    if starts_with_annex_b(packet) {
        out.extend_from_slice(packet);
        return true;
    }
    if !matches!(nal_length_size, 1 | 2 | 4) {
        return false;
    }
    let mut cursor = 0usize;
    while cursor < packet.len() {
        if cursor + nal_length_size > packet.len() {
            out.clear();
            return false;
        }
        let nalu_len = match nal_length_size {
            1 => usize::from(packet[cursor]),
            2 => usize::from(u16::from_be_bytes([packet[cursor], packet[cursor + 1]])),
            4 => u32::from_be_bytes([
                packet[cursor],
                packet[cursor + 1],
                packet[cursor + 2],
                packet[cursor + 3],
            ]) as usize,
            _ => return false,
        };
        cursor += nal_length_size;
        if nalu_len == 0 || cursor + nalu_len > packet.len() {
            out.clear();
            return false;
        }
        out.extend_from_slice(&ANNEX_B_START);
        out.extend_from_slice(&packet[cursor..cursor + nalu_len]);
        cursor += nalu_len;
    }
    true
}
