//! Bitstream framing helpers (`avcC`/`hvcC` Annex-B CSD, `av1C`, `OpusHead`, and NAL conversion).

const ANNEX_B_START: [u8; 4] = [0x00, 0x00, 0x00, 0x01];
const OPUS_HEAD_MAGIC: &[u8; 8] = b"OpusHead";

/// Default Opus seek pre-roll recommended by RFC 7845 (80 ms in nanoseconds).
pub const OPUS_DEFAULT_SEEK_PRE_ROLL_NS: u64 = 80_000_000;

/// Minimum `OpusHead` byte length for channel mapping family 0.
const OPUS_HEAD_MIN_LEN: usize = 19;

/// Parsed and validated ISO BMFF `av1C` (`AV1CodecConfigurationRecord`).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Av1Config {
    /// AV1 profile (`0` = Main, `1` = High, `2` = Professional).
    pub seq_profile: u8,
    /// AV1 level index (`0..=31`).
    pub seq_level_idx_0: u8,
    /// AV1 tier (`0` = Main, `1` = High).
    pub seq_tier_0: u8,
    /// Decoded bit depth (`8`, `10`, or `12`).
    pub bit_depth: u8,
    /// Whether the stream is monochrome.
    pub monochrome: bool,
    /// Horizontal chroma subsampling flag.
    pub chroma_subsampling_x: bool,
    /// Vertical chroma subsampling flag.
    pub chroma_subsampling_y: bool,
    /// Chroma sample position (`0..=3`).
    pub chroma_sample_position: u8,
    /// Initial presentation delay in frames minus one, if present.
    pub initial_presentation_delay_minus_one: Option<u8>,
    /// Optional `configOBUs` payload following the 4-byte `av1C` header.
    pub config_obus: Vec<u8>,
}

/// Parsed and validated RFC 7845 `OpusHead` identification header.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct OpusHead {
    /// Header version (`0..=15`; standard is `1`).
    pub version: u8,
    /// Output channel count (`1..=255`).
    pub channels: u8,
    /// Encoder pre-skip sample count at 48 kHz.
    pub pre_skip: u16,
    /// Original input sample rate in Hz (informational).
    pub input_sample_rate: u32,
    /// Output gain in Q7.8 dB.
    pub output_gain: i16,
    /// Channel mapping family (`0` = RTP mono/stereo, `1` = Vorbis order, `255` = discrete).
    pub mapping_family: u8,
}

impl OpusHead {
    /// Convert [`Self::pre_skip`] (samples at 48 kHz) into nanoseconds for Android `csd-1`.
    #[must_use]
    pub const fn pre_skip_ns(&self) -> u64 {
        (self.pre_skip as u64) * 1_000_000_000 / 48_000
    }

    /// Encode [`Self::pre_skip_ns`] as native-endian bytes for Android `AMediaFormat` `csd-1`.
    #[must_use]
    pub const fn pre_skip_csd_bytes(&self) -> [u8; 8] {
        self.pre_skip_ns().to_ne_bytes()
    }

    /// Encode the default seek pre-roll (80 ms) as native-endian bytes for Android `AMediaFormat` `csd-2`.
    #[must_use]
    pub const fn default_seek_pre_roll_csd_bytes() -> [u8; 8] {
        OPUS_DEFAULT_SEEK_PRE_ROLL_NS.to_ne_bytes()
    }
}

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

/// Parse and validate an ISO BMFF `av1C` (`AV1CodecConfigurationRecord`).
///
/// Enforces the 4-byte header rules from AV1-ISOBMFF §2.3.3 (`marker == 1`, `version == 1`,
/// `seq_profile <= 2`, valid `high_bitdepth`/`twelve_bit` combination, and zero reserved bits).
#[must_use]
pub fn parse_av1c(data: &[u8]) -> Option<Av1Config> {
    if data.len() < 4 || data[0] != 0x81 {
        return None;
    }
    let seq_profile = (data[1] >> 5) & 0x07;
    if seq_profile > 2 {
        return None;
    }
    let seq_level_idx_0 = data[1] & 0x1f;
    let seq_tier_0 = (data[2] >> 7) & 0x01;
    let high_bitdepth = (data[2] & 0x40) != 0;
    let twelve_bit = (data[2] & 0x20) != 0;
    let bit_depth = match (high_bitdepth, twelve_bit) {
        (false, false) => 8,
        (true, false) => 10,
        (true, true) => 12,
        (false, true) => return None,
    };
    let monochrome = (data[2] & 0x10) != 0;
    let chroma_subsampling_x = (data[2] & 0x08) != 0;
    let chroma_subsampling_y = (data[2] & 0x04) != 0;
    let chroma_sample_position = data[2] & 0x03;

    if (data[3] & 0xe0) != 0 {
        return None;
    }
    let initial_presentation_delay_present = (data[3] & 0x10) != 0;
    let initial_presentation_delay_minus_one = if initial_presentation_delay_present {
        Some(data[3] & 0x0f)
    } else if (data[3] & 0x0f) == 0 {
        None
    } else {
        return None;
    };

    Some(Av1Config {
        seq_profile,
        seq_level_idx_0,
        seq_tier_0,
        bit_depth,
        monochrome,
        chroma_subsampling_x,
        chroma_subsampling_y,
        chroma_sample_position,
        initial_presentation_delay_minus_one,
        config_obus: data[4..].to_vec(),
    })
}

/// Parse and validate an RFC 7845 `OpusHead` identification header.
///
/// Validates magic signature, version (`<= 15`), channel count (`>= 1`), and channel mapping
/// table bounds for non-zero mapping families.
#[must_use]
pub fn parse_opus_head(data: &[u8]) -> Option<OpusHead> {
    if data.len() < OPUS_HEAD_MIN_LEN || &data[0..8] != OPUS_HEAD_MAGIC {
        return None;
    }
    let version = data[8];
    if version > 15 {
        return None;
    }
    let channels = data[9];
    if channels == 0 {
        return None;
    }
    let pre_skip = u16::from_le_bytes([data[10], data[11]]);
    let input_sample_rate = u32::from_le_bytes([data[12], data[13], data[14], data[15]]);
    let output_gain = i16::from_le_bytes([data[16], data[17]]);
    let mapping_family = data[18];

    if mapping_family == 0 {
        if channels > 2 {
            return None;
        }
    } else {
        let table_len = 2usize.checked_add(usize::from(channels))?;
        let required = OPUS_HEAD_MIN_LEN.checked_add(table_len)?;
        if data.len() < required {
            return None;
        }
        let stream_count = data[19];
        let coupled_count = data[20];
        if stream_count == 0 || coupled_count > stream_count {
            return None;
        }
        let max_decoded = u16::from(stream_count) + u16::from(coupled_count);
        if max_decoded > 255 {
            return None;
        }
        let mapping = &data[21..required];
        for &idx in mapping {
            if idx != 255 && u16::from(idx) >= max_decoded {
                return None;
            }
        }
    }

    Some(OpusHead {
        version,
        channels,
        pre_skip,
        input_sample_rate,
        output_gain,
        mapping_family,
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parse_valid_av1c_with_and_without_obus() {
        // Profile 0, level 8 (4.0), tier 0, 8-bit 4:2:0, delay present (= 3 -> 4 frames), 2 OBU bytes
        let av1c = [0x81, 0x08, 0x0c, 0x13, 0x0a, 0x05];
        let cfg = parse_av1c(&av1c).expect("valid av1C");
        assert_eq!(cfg.seq_profile, 0);
        assert_eq!(cfg.seq_level_idx_0, 8);
        assert_eq!(cfg.seq_tier_0, 0);
        assert_eq!(cfg.bit_depth, 8);
        assert!(!cfg.monochrome);
        assert!(cfg.chroma_subsampling_x);
        assert!(cfg.chroma_subsampling_y);
        assert_eq!(cfg.chroma_sample_position, 0);
        assert_eq!(cfg.initial_presentation_delay_minus_one, Some(3));
        assert_eq!(cfg.config_obus, vec![0x0a, 0x05]);

        // Profile 2, level 13, tier 1, 12-bit, monochrome, no delay, no OBUs
        let av1c_12b = [0x81, (2 << 5) | 13, 0x80 | 0x40 | 0x20 | 0x10 | 0x0c | 0x02, 0x00];
        let cfg2 = parse_av1c(&av1c_12b).expect("valid 12-bit av1C");
        assert_eq!(cfg2.seq_profile, 2);
        assert_eq!(cfg2.seq_level_idx_0, 13);
        assert_eq!(cfg2.seq_tier_0, 1);
        assert_eq!(cfg2.bit_depth, 12);
        assert!(cfg2.monochrome);
        assert_eq!(cfg2.chroma_sample_position, 2);
        assert_eq!(cfg2.initial_presentation_delay_minus_one, None);
        assert!(cfg2.config_obus.is_empty());

        // 10-bit profile 0
        let av1c_10b = [0x81, 0x04, 0x4c, 0x00];
        assert_eq!(parse_av1c(&av1c_10b).expect("valid 10-bit av1C").bit_depth, 10);
    }

    #[test]
    fn reject_malformed_av1c() {
        assert_eq!(parse_av1c(&[]), None);
        assert_eq!(parse_av1c(&[0x81, 0x08, 0x0c]), None); // truncated
        assert_eq!(parse_av1c(&[0x01, 0x08, 0x0c, 0x00]), None); // marker = 0
        assert_eq!(parse_av1c(&[0x82, 0x08, 0x0c, 0x00]), None); // version = 2
        assert_eq!(parse_av1c(&[0x81, 3 << 5, 0x0c, 0x00]), None); // invalid profile 3
        assert_eq!(parse_av1c(&[0x81, 0x08, 0x20, 0x00]), None); // twelve_bit without high_bitdepth
        assert_eq!(parse_av1c(&[0x81, 0x08, 0x0c, 0x20]), None); // non-zero upper reserved bits
        assert_eq!(parse_av1c(&[0x81, 0x08, 0x0c, 0x01]), None); // non-zero delay field when absent
    }

    #[test]
    fn parse_valid_opus_head_and_csd_helpers() {
        let mut head = Vec::new();
        head.extend_from_slice(b"OpusHead");
        head.push(1); // version
        head.push(2); // stereo
        head.extend_from_slice(&312u16.to_le_bytes()); // standard 6.5 ms pre-skip
        head.extend_from_slice(&48_000u32.to_le_bytes());
        head.extend_from_slice(&(-256i16).to_le_bytes()); // -1 dB
        head.push(0); // mapping family 0

        let parsed = parse_opus_head(&head).expect("valid stereo OpusHead");
        assert_eq!(parsed.version, 1);
        assert_eq!(parsed.channels, 2);
        assert_eq!(parsed.pre_skip, 312);
        assert_eq!(parsed.input_sample_rate, 48_000);
        assert_eq!(parsed.output_gain, -256);
        assert_eq!(parsed.mapping_family, 0);
        assert_eq!(parsed.pre_skip_ns(), 6_500_000);
        assert_eq!(u64::from_ne_bytes(parsed.pre_skip_csd_bytes()), 6_500_000);
        assert_eq!(
            u64::from_ne_bytes(OpusHead::default_seek_pre_roll_csd_bytes()),
            80_000_000
        );

        // Mapping family 1: 5.1 surround (6 channels = 4 streams, 2 coupled)
        let mut surround = Vec::new();
        surround.extend_from_slice(b"OpusHead");
        surround.push(1);
        surround.push(6);
        surround.extend_from_slice(&3840u16.to_le_bytes());
        surround.extend_from_slice(&48_000u32.to_le_bytes());
        surround.extend_from_slice(&0i16.to_le_bytes());
        surround.push(1); // mapping family 1
        surround.push(4); // stream_count
        surround.push(2); // coupled_count
        surround.extend_from_slice(&[0, 4, 1, 2, 3, 5]);
        let parsed_51 = parse_opus_head(&surround).expect("valid 5.1 OpusHead");
        assert_eq!(parsed_51.channels, 6);
        assert_eq!(parsed_51.pre_skip_ns(), 80_000_000);
    }

    #[test]
    fn reject_malformed_opus_head() {
        assert_eq!(parse_opus_head(&[]), None);
        assert_eq!(parse_opus_head(&[0u8; 18]), None); // too short

        let mut bad_magic = *b"OpusTags\x01\x02\x00\x00\x80\xbb\x00\x00\x00\x00\x00";
        assert_eq!(parse_opus_head(&bad_magic), None);

        bad_magic[0..8].copy_from_slice(b"OpusHead");
        bad_magic[8] = 16; // version > 15
        assert_eq!(parse_opus_head(&bad_magic), None);

        bad_magic[8] = 1;
        bad_magic[9] = 0; // 0 channels
        assert_eq!(parse_opus_head(&bad_magic), None);

        bad_magic[9] = 3; // family 0 with > 2 channels
        assert_eq!(parse_opus_head(&bad_magic), None);

        // family 1 missing channel mapping table
        bad_magic[9] = 2;
        bad_magic[18] = 1;
        assert_eq!(parse_opus_head(&bad_magic), None);

        // family 1 with coupled > streams
        let mut bad_map = bad_magic.to_vec();
        bad_map.extend_from_slice(&[1, 2, 0, 1]);
        assert_eq!(parse_opus_head(&bad_map), None);

        // family 1 with out-of-range channel index
        bad_map[19] = 1;
        bad_map[20] = 1;
        bad_map[22] = 2; // max valid decoded index is 1 (or 255 for silence)
        assert_eq!(parse_opus_head(&bad_map), None);

        // 255 (silent channel) is valid
        bad_map[22] = 255;
        assert!(parse_opus_head(&bad_map).is_some());
    }
}
