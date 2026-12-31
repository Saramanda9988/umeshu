//! Pure-Rust OpenType/TrueType SFNT and TrueType Collection (`.ttc`) reader
//! and `name` table serializer.
//!
//! Shared across Android (`umeshu-host` FFI), macOS/desktop (`umeshu-cli`), and
//! virtual TTC alias synthesis ([`crate::ttc`]) so font binary parsing lives in
//! exactly one place.

use std::collections::HashMap;
use std::fs::File;
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::path::Path;

/// TTC collection magic (`"ttcf"`).
pub const TTC_MAGIC: [u8; 4] = *b"ttcf";
/// Standard TrueType SFNT version (`0x00010000`).
pub const SFNT_TRUETYPE: [u8; 4] = [0x00, 0x01, 0x00, 0x00];
/// OpenType CFF SFNT version (`"OTTO"`).
pub const SFNT_OPENTYPE_CFF: [u8; 4] = *b"OTTO";
/// Apple TrueType SFNT version (`"true"`).
pub const SFNT_APPLE_TRUE: [u8; 4] = *b"true";
/// OpenType `name` table tag.
pub const NAME_TAG: [u8; 4] = *b"name";

const MAX_FACES: usize = 128;
const MAX_TABLES_PER_FACE: usize = 256;
const MAX_NAME_TABLE_BYTES: u32 = 1024 * 1024;

/// A single OpenType SFNT `TableRecord` entry.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct TableRecord {
    /// Four-byte OpenType table tag (e.g. `b"CFF "`, `b"name"`).
    pub tag: [u8; 4],
    /// Big-endian OpenType table checksum.
    pub checksum: u32,
    /// Byte offset from the start of the `.ttf`/`.otf`/`.ttc` file.
    pub offset: u32,
    /// Unpadded byte length of the table.
    pub length: u32,
}

/// Parsed SFNT directory metadata for one face inside a font or collection.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ParsedFace {
    /// Four-byte SFNT version (`0x00010000`, `OTTO`, or `true`).
    pub sfnt_version: [u8; 4],
    /// Table records sorted in ascending tag order.
    pub tables: Vec<TableRecord>,
    /// Extracted family name from the face's `name` table (preferring Name ID 16/1).
    pub family_name: Option<String>,
}

/// Returns `true` for supported SFNT outline container tags.
pub fn is_supported_sfnt_version(tag: [u8; 4]) -> bool {
    tag == SFNT_TRUETYPE || tag == SFNT_OPENTYPE_CFF || tag == SFNT_APPLE_TRUE
}

/// Round `n` up to the next 4-byte OpenType alignment boundary.
pub const fn align4(n: usize) -> usize {
    (n + 3) & !3
}

/// Compute the OpenType table checksum over `data` (zero-padded to 4 bytes).
pub fn opentype_checksum(data: &[u8]) -> u32 {
    let mut sum = 0u32;
    let mut chunks = data.chunks_exact(4);
    for chunk in &mut chunks {
        sum = sum.wrapping_add(u32::from_be_bytes([chunk[0], chunk[1], chunk[2], chunk[3]]));
    }
    let rem = chunks.remainder();
    if !rem.is_empty() {
        let mut tail = [0u8; 4];
        tail[..rem.len()].copy_from_slice(rem);
        sum = sum.wrapping_add(u32::from_be_bytes(tail));
    }
    sum
}

/// Read all unique family names exposed by a `.ttf`, `.otf`, or `.ttc` file.
///
/// Returns an empty vector if the file is not a valid SFNT/TTC font.
pub fn read_font_families(path: &Path) -> io::Result<Vec<String>> {
    let mut file = File::open(path)?;
    let file_len = file.metadata()?.len();
    let Some(faces) = parse_font_faces(&mut file, file_len)? else {
        return Ok(Vec::new());
    };
    let mut families = Vec::new();
    for face in faces {
        if let Some(name) = face.family_name
            && !families.contains(&name)
        {
            families.push(name);
        }
    }
    Ok(families)
}

/// Parse every face directory and primary family name in an open SFNT or TTC file.
///
/// Returns `Ok(None)` when the stream is malformed, truncated, or uses an
/// unsupported container format.
pub fn parse_font_faces(file: &mut File, file_len: u64) -> io::Result<Option<Vec<ParsedFace>>> {
    if file_len < 12 {
        return Ok(None);
    }
    let mut header = [0u8; 12];
    if read_exact_at(file, 0, &mut header).is_err() {
        return Ok(None);
    }
    let magic: [u8; 4] = header[0..4].try_into().unwrap();
    let face_offsets: Vec<u64> = if magic == TTC_MAGIC {
        let num_fonts = read_u32_be(&header, 8).unwrap_or(0) as usize;
        if num_fonts == 0 || num_fonts > MAX_FACES {
            return Ok(None);
        }
        let table_bytes = num_fonts * 4;
        if 12 + table_bytes as u64 > file_len {
            return Ok(None);
        }
        let mut raw = vec![0u8; table_bytes];
        if read_exact_at(file, 12, &mut raw).is_err() {
            return Ok(None);
        }
        (0..num_fonts)
            .map(|i| u64::from(read_u32_be(&raw, i * 4).unwrap_or(0)))
            .collect()
    } else if is_supported_sfnt_version(magic) {
        vec![0u64]
    } else {
        return Ok(None);
    };

    let mut name_cache: HashMap<(u32, u32), Option<String>> = HashMap::new();
    let mut faces = Vec::with_capacity(face_offsets.len());

    for face_off in face_offsets {
        if face_off.checked_add(12).is_none_or(|end| end > file_len) {
            return Ok(None);
        }
        let mut dir_hdr = [0u8; 12];
        if read_exact_at(file, face_off, &mut dir_hdr).is_err() {
            return Ok(None);
        }
        let sfnt_version: [u8; 4] = dir_hdr[0..4].try_into().unwrap();
        if !is_supported_sfnt_version(sfnt_version) {
            return Ok(None);
        }
        let num_tables = read_u16_be(&dir_hdr, 4).unwrap_or(0) as usize;
        if num_tables == 0 || num_tables > MAX_TABLES_PER_FACE {
            return Ok(None);
        }
        let records_len = num_tables * 16;
        if face_off
            .checked_add(12 + records_len as u64)
            .is_none_or(|end| end > file_len)
        {
            return Ok(None);
        }
        let mut records_buf = vec![0u8; records_len];
        if read_exact_at(file, face_off + 12, &mut records_buf).is_err() {
            return Ok(None);
        }

        let mut tables = Vec::with_capacity(num_tables);
        let mut name_loc = None;
        for i in 0..num_tables {
            let base = i * 16;
            let tag: [u8; 4] = records_buf[base..base + 4].try_into().unwrap();
            let checksum = read_u32_be(&records_buf, base + 4).unwrap();
            let offset = read_u32_be(&records_buf, base + 8).unwrap();
            let length = read_u32_be(&records_buf, base + 12).unwrap();
            if u64::from(offset)
                .checked_add(u64::from(length))
                .is_none_or(|end| end > file_len)
            {
                return Ok(None);
            }
            if tag == NAME_TAG {
                name_loc = Some((offset, length));
            }
            tables.push(TableRecord {
                tag,
                checksum,
                offset,
                length,
            });
        }
        tables.sort_by_key(|r| r.tag);

        let family_name = if let Some((off, len)) = name_loc {
            if let Some(cached) = name_cache.get(&(off, len)) {
                cached.clone()
            } else {
                let parsed = read_family_name(file, off, len)?;
                name_cache.insert((off, len), parsed.clone());
                parsed
            }
        } else {
            None
        };

        faces.push(ParsedFace {
            sfnt_version,
            tables,
            family_name,
        });
    }

    Ok(Some(faces))
}

/// Build a valid OpenType Format 0 `name` table for an alias face with both
/// Macintosh Roman (platform 1, encoding 0, language 0) and Windows Unicode BMP
/// (platform 3, encoding 1, language `0x0409`) records in strictly ascending
/// `(platformID, encodingID, languageID, nameID)` order.
pub fn build_name_table(family: &str) -> Vec<u8> {
    let unique = format!("Umeshu Compat: {family} Regular");
    let ps = postscript_name(family);
    let entries: [(u16, &str); 8] = [
        (1, family),
        (2, "Regular"),
        (3, &unique),
        (4, family),
        (5, "Version 1.0"),
        (6, &ps),
        (16, family),
        (17, "Regular"),
    ];

    let mut records: Vec<(u16, u16, u16, u16, Vec<u8>)> = Vec::with_capacity(entries.len() * 2);
    for (name_id, text) in entries {
        records.push((1, 0, 0, name_id, text.as_bytes().to_vec()));
    }
    for (name_id, text) in entries {
        let mut utf16be = Vec::with_capacity(text.len() * 2);
        for unit in text.encode_utf16() {
            utf16be.extend_from_slice(&unit.to_be_bytes());
        }
        records.push((3, 1, 0x0409, name_id, utf16be));
    }

    let count = records.len() as u16;
    let string_offset = 6u16 + count * 12;
    let mut out = Vec::with_capacity(usize::from(string_offset) + 512);
    out.extend_from_slice(&0u16.to_be_bytes());
    out.extend_from_slice(&count.to_be_bytes());
    out.extend_from_slice(&string_offset.to_be_bytes());

    let mut string_storage = Vec::with_capacity(512);
    for (platform, encoding, language, name_id, bytes) in records {
        let off = string_storage.len() as u16;
        let len = bytes.len() as u16;
        out.extend_from_slice(&platform.to_be_bytes());
        out.extend_from_slice(&encoding.to_be_bytes());
        out.extend_from_slice(&language.to_be_bytes());
        out.extend_from_slice(&name_id.to_be_bytes());
        out.extend_from_slice(&len.to_be_bytes());
        out.extend_from_slice(&off.to_be_bytes());
        string_storage.extend_from_slice(&bytes);
    }
    out.extend_from_slice(&string_storage);
    out
}

/// Write an SFNT OffsetTable header and sorted `TableRecord` directory.
pub fn write_sfnt_directory<W: Write>(
    writer: &mut W,
    sfnt_version: [u8; 4],
    tables: &[TableRecord],
) -> io::Result<()> {
    let num_tables = tables.len() as u16;
    let (search_range, entry_selector, range_shift) = sfnt_search_params(num_tables);
    writer.write_all(&sfnt_version)?;
    writer.write_all(&num_tables.to_be_bytes())?;
    writer.write_all(&search_range.to_be_bytes())?;
    writer.write_all(&entry_selector.to_be_bytes())?;
    writer.write_all(&range_shift.to_be_bytes())?;
    for rec in tables {
        writer.write_all(&rec.tag)?;
        writer.write_all(&rec.checksum.to_be_bytes())?;
        writer.write_all(&rec.offset.to_be_bytes())?;
        writer.write_all(&rec.length.to_be_bytes())?;
    }
    Ok(())
}

fn read_u16_be(buf: &[u8], off: usize) -> Option<u16> {
    let bytes: [u8; 2] = buf.get(off..off + 2)?.try_into().ok()?;
    Some(u16::from_be_bytes(bytes))
}

fn read_u32_be(buf: &[u8], off: usize) -> Option<u32> {
    let bytes: [u8; 4] = buf.get(off..off + 4)?.try_into().ok()?;
    Some(u32::from_be_bytes(bytes))
}

fn read_exact_at(file: &mut File, offset: u64, buf: &mut [u8]) -> io::Result<()> {
    file.seek(SeekFrom::Start(offset))?;
    file.read_exact(buf)
}

fn read_family_name(file: &mut File, offset: u32, length: u32) -> io::Result<Option<String>> {
    if !(6..=MAX_NAME_TABLE_BYTES).contains(&length) {
        return Ok(None);
    }
    let mut buf = vec![0u8; length as usize];
    if read_exact_at(file, u64::from(offset), &mut buf).is_err() {
        return Ok(None);
    }
    let count = read_u16_be(&buf, 2).unwrap_or(0) as usize;
    let string_offset = read_u16_be(&buf, 4).unwrap_or(0) as usize;
    if 6 + count * 12 > buf.len() || string_offset > buf.len() {
        return Ok(None);
    }

    let mut best: Option<(u8, String)> = None;
    for i in 0..count {
        let rec = 6 + i * 12;
        let platform = read_u16_be(&buf, rec).unwrap();
        let encoding = read_u16_be(&buf, rec + 2).unwrap();
        let language = read_u16_be(&buf, rec + 4).unwrap();
        let name_id = read_u16_be(&buf, rec + 6).unwrap();
        let str_len = read_u16_be(&buf, rec + 8).unwrap() as usize;
        let str_off = read_u16_be(&buf, rec + 10).unwrap() as usize;
        if !matches!(name_id, 1 | 16) || str_len == 0 {
            continue;
        }
        let Some(slice) = buf.get(string_offset + str_off..string_offset + str_off + str_len)
        else {
            continue;
        };

        let (priority, decoded) = if matches!(platform, 0 | 3) && str_len.is_multiple_of(2) {
            let units: Vec<u16> = slice
                .chunks_exact(2)
                .map(|c| u16::from_be_bytes([c[0], c[1]]))
                .collect();
            let Ok(text) = String::from_utf16(&units) else {
                continue;
            };
            let prio = match (platform, language, name_id) {
                (3, 0x0409, 16) => 0,
                (3, 0x0409, 1) => 1,
                (3, _, 16) => 2,
                (3, _, 1) => 3,
                (_, _, 16) => 4,
                _ => 5,
            };
            (prio, text)
        } else if platform == 1 && encoding == 0 {
            if !slice.iter().all(|b| b.is_ascii()) {
                continue;
            }
            let text = String::from_utf8_lossy(slice).into_owned();
            let prio = match (language, name_id) {
                (0, 16) => 6,
                (0, 1) => 7,
                _ => 8,
            };
            (prio, text)
        } else {
            continue;
        };

        let trimmed = decoded.trim();
        if trimmed.is_empty() || trimmed.chars().any(char::is_control) {
            continue;
        }
        if best
            .as_ref()
            .is_none_or(|(best_prio, _)| priority < *best_prio)
        {
            best = Some((priority, trimmed.to_string()));
        }
    }
    Ok(best.map(|(_, s)| s))
}

fn postscript_name(family: &str) -> String {
    let ps: String = family
        .chars()
        .filter(|c| c.is_ascii_alphanumeric() || *c == '-')
        .collect();
    if ps.is_empty() {
        "UmeshuAlias".to_string()
    } else {
        ps
    }
}

fn sfnt_search_params(num_tables: u16) -> (u16, u16, u16) {
    let mut max_pow2 = 1u16;
    let mut entry_selector = 0u16;
    while max_pow2.saturating_mul(2) <= num_tables {
        max_pow2 *= 2;
        entry_selector += 1;
    }
    let search_range = max_pow2 * 16;
    let range_shift = num_tables * 16 - search_range;
    (search_range, entry_selector, range_shift)
}

pub(crate) const OS2_TAG: [u8; 4] = *b"OS/2";
pub(crate) const JIS: u32 = 1 << 17;
pub(crate) const GBK: u32 = 1 << 18;
pub(crate) const BIG5: u32 = 1 << 20;

#[derive(Default)]
pub(crate) struct Coverage {
    pub pages: [u32; 2],
    pub glyphs: u32,
    os2: Vec<u8>,
}

impl Coverage {
    pub fn read(file: &mut File, face: &ParsedFace) -> io::Result<Self> {
        let mut table = |tag, limit| -> io::Result<Vec<u8>> {
            let Some(rec) = face
                .tables
                .iter()
                .find(|t| t.tag == tag && t.length <= limit)
            else {
                return Ok(Vec::new());
            };
            let mut buf = vec![0; rec.length as usize];
            read_exact_at(file, rec.offset.into(), &mut buf)?;
            Ok(buf)
        };
        let os2 = table(OS2_TAG, 4096)?;
        let pages = if os2.len() >= 86 && read_u16_be(&os2, 0) != Some(0) {
            [
                read_u32_be(&os2, 78).unwrap(),
                read_u32_be(&os2, 82).unwrap(),
            ]
        } else {
            [0; 2]
        };
        let cmap = table(*b"cmap", 4 * 1024 * 1024)?;
        Ok(Self {
            pages,
            glyphs: cmap_coverage(&cmap),
            os2,
        })
    }

    pub fn alias_os2(&self, bit: u32) -> Option<Vec<u8>> {
        if self.glyphs & bit == 0 || self.pages[0] & bit != 0 {
            return None;
        }
        let mut bytes = self.os2.clone();
        match read_u16_be(&bytes, 0)? {
            0 if bytes.len() == 78 => {
                bytes[..2].copy_from_slice(&1u16.to_be_bytes());
                bytes.resize(86, 0);
            }
            1..=5 if bytes.len() >= 86 => {}
            _ => return None,
        }
        bytes[78..82].copy_from_slice(&(self.pages[0] | bit).to_be_bytes());
        Some(bytes)
    }
}

fn cmap_coverage(cmap: &[u8]) -> u32 {
    if read_u16_be(cmap, 0) != Some(0) {
        return 0;
    }
    let mut mask = 0;
    for i in 0..read_u16_be(cmap, 2).unwrap_or(0).min(64) {
        let rec = 4 + usize::from(i) * 8;
        if !matches!(
            (read_u16_be(cmap, rec), read_u16_be(cmap, rec + 2)),
            (Some(0), _) | (Some(3), Some(1 | 10))
        ) {
            continue;
        }
        let Some(sub) = read_u32_be(cmap, rec + 4).and_then(|off| cmap.get(off as usize..)) else {
            continue;
        };
        let len = match read_u16_be(sub, 0) {
            Some(4) => read_u16_be(sub, 2).map(u32::from),
            Some(12) => read_u32_be(sub, 4),
            _ => None,
        };
        let Some(sub) = len.and_then(|l| sub.get(..l as usize)) else {
            continue;
        };
        for (bit, sample) in [
            (JIS, "あいアカ日本語"),
            (GBK, "中国汉语简体"),
            (BIG5, "中國漢語繁體"),
        ] {
            if sample
                .encode_utf16()
                .all(|c| cmap_glyph(sub, c).is_some_and(|g| g != 0))
            {
                mask |= bit;
            }
        }
    }
    mask
}

// Look up BMP samples in Unicode subtables. Zero denotes .notdef even when
// the code point lies inside a segment with a nonzero idDelta.
fn cmap_glyph(sub: &[u8], code: u16) -> Option<u16> {
    match read_u16_be(sub, 0)? {
        4 => {
            let segments = read_u16_be(sub, 6)?;
            if !segments.is_multiple_of(2) {
                return None;
            }
            let n = usize::from(segments) / 2;
            sub.get(..16 + 8 * n)?;
            let ends = sub.get(14..14 + 2 * n)?.as_chunks::<2>().0;
            let i = ends.partition_point(|v| u16::from_be_bytes(*v) < code);
            ends.get(i)?;
            let start = read_u16_be(sub, 16 + 2 * n + 2 * i)?;
            let distance = usize::from(code.checked_sub(start)?);
            let delta = read_u16_be(sub, 16 + 4 * n + 2 * i)?;
            let pos = 16 + 6 * n + 2 * i;
            let offset = usize::from(read_u16_be(sub, pos)?);
            let glyph = if offset == 0 {
                code
            } else {
                let at = pos + offset + 2 * distance;
                if !offset.is_multiple_of(2) || at < 16 + 8 * n {
                    return None;
                }
                let g = read_u16_be(sub, at)?;
                if g == 0 {
                    return None;
                }
                g
            };
            Some(glyph.wrapping_add(delta))
        }
        12 => {
            let count = read_u32_be(sub, 12)? as usize;
            let groups = sub.get(16..)?.as_chunks::<12>().0.get(..count)?;
            let code = u32::from(code);
            let i = groups.partition_point(|g| read_u32_be(g, 4).unwrap() < code);
            let group = groups.get(i)?;
            let distance = code.checked_sub(read_u32_be(group, 0)?)?;
            u16::try_from(read_u32_be(group, 8)?.checked_add(distance)?).ok()
        }
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn format4_delta_and_indirect_missing_glyphs() {
        let mut sub: Vec<u8> = [
            4u16, 36, 0, 4, 4, 1, 0, 66, 65535, 0, 65, 65535, 2, 1, 4, 0, 7, 0,
        ]
        .into_iter()
        .flat_map(u16::to_be_bytes)
        .collect();
        assert_eq!(cmap_glyph(&sub, 65), Some(9));
        assert_eq!(cmap_glyph(&sub, 66), None);
        assert_eq!(cmap_glyph(&sub[..33], 65), None);
        sub[28..30].fill(0);
        assert_eq!(cmap_glyph(&sub, 65), Some(67));
    }

    #[test]
    fn incomplete_kana_and_truncated_cmap_never_authorize_jis() {
        let mut cmap: Vec<_> = [0u16, 1, 3, 10, 0, 12, 12, 0]
            .into_iter()
            .flat_map(u16::to_be_bytes)
            .collect();
        for word in [28u32, 0, 1, 0x4e00, 0x9fff, 1] {
            cmap.extend(word.to_be_bytes());
        }
        assert_eq!(cmap_coverage(&cmap), GBK | BIG5);
        for end in 0..cmap.len() {
            assert_eq!(cmap_coverage(&cmap[..end]), 0);
        }
        let c = Coverage {
            pages: [GBK, 0],
            glyphs: GBK,
            os2: vec![0; 86],
        };
        assert!(c.alias_os2(GBK).is_none());
        assert!(c.alias_os2(JIS).is_none());
    }

    #[test]
    fn os2_v0_upgrade_requires_coverage() {
        let mut c = Coverage {
            os2: vec![0; 78],
            glyphs: JIS,
            ..Default::default()
        };
        assert!(c.alias_os2(GBK).is_none());
        let patched = c.alias_os2(JIS).unwrap();
        assert_eq!(patched.len(), 86);
        assert_eq!(read_u16_be(&patched, 0), Some(1));
        assert_eq!(read_u32_be(&patched, 78), Some(JIS));
        c.os2.truncate(77);
        assert!(c.alias_os2(JIS).is_none());
    }
}
