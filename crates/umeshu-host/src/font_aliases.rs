//! Synthesize lightweight OpenType TrueType Collection (`.ttc`) font aliases
//! for Windows and Unity OS font fallback lookups.
//!
//! Engines such as Unity (`UnityPlayer.dll`) bypass Wine's `FontSubstitutes`
//! registry and scan `C:\Windows\Fonts\*.{ttf,ttc,otf}` directly via FreeType,
//! matching `face->family_name` against hardcoded Windows family names
//! (`Arial`, `Arial Unicode MS`, `Microsoft Sans Serif`, `Microsoft YaHei`,
//! `MS Gothic`, `Malgun Gothic`, `Gulim`, `Nirmala UI`, etc.).
//!
//! Because all faces in a `.ttc` share glyph tables (`CFF `, `glyf`, `cmap`,
//! `hmtx`, `GSUB`, `GPOS`, etc.) by file offset, appending virtual alias faces
//! that point to the source font's existing tables with freshly generated
//! `name` tables adds only ~20 KB overhead while preserving every original face
//! untouched. The synthesized collection is cached once in a shared directory
//! across prefixes and symlinked into each Wine prefix.

use crate::paths::reject_link;
use std::collections::{HashMap, HashSet};
use std::fs::{self, File};
use std::hash::{DefaultHasher, Hash, Hasher};
use std::io::{self, BufWriter, Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::UNIX_EPOCH;

const CACHE_SCHEMA_VERSION: &str = "v1";
const TTC_MAGIC: [u8; 4] = *b"ttcf";
const SFNT_TRUETYPE: [u8; 4] = [0x00, 0x01, 0x00, 0x00];
const SFNT_OPENTYPE_CFF: [u8; 4] = *b"OTTO";
const SFNT_APPLE_TRUE: [u8; 4] = *b"true";
const NAME_TAG: [u8; 4] = *b"name";
const MAX_FACES: usize = 128;
const MAX_TABLES_PER_FACE: usize = 256;

static TMP_COUNTER: AtomicU64 = AtomicU64::new(0);

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum AliasRegion {
    Sc,
    Jp,
    Tc,
    Kr,
}

/// Windows / Unity fallback family names synthesized as lightweight virtual
/// faces in `umeshu_cjk.ttc` whenever absent from the system CJK font.
const COMPAT_ALIASES: &[(&str, AliasRegion)] = &[
    // Unity Windows fallback list (`UnityPlayer.dll`) + standard Windows UI fonts
    ("Arial", AliasRegion::Sc),
    ("Arial Unicode MS", AliasRegion::Sc),
    ("Microsoft Sans Serif", AliasRegion::Sc),
    ("Microsoft YaHei", AliasRegion::Sc),
    ("SimSun", AliasRegion::Sc),
    ("SimHei", AliasRegion::Sc),
    ("MS Gothic", AliasRegion::Jp),
    ("MS PGothic", AliasRegion::Jp),
    ("MS UI Gothic", AliasRegion::Jp),
    ("Meiryo", AliasRegion::Jp),
    ("Yu Gothic", AliasRegion::Jp),
    ("Microsoft JhengHei", AliasRegion::Tc),
    ("MingLiU", AliasRegion::Tc),
    ("Malgun Gothic", AliasRegion::Kr),
    ("Gulim", AliasRegion::Kr),
    ("Tahoma", AliasRegion::Sc),
    ("Segoe UI", AliasRegion::Sc),
    ("Nirmala UI", AliasRegion::Sc),
];

#[derive(Debug, Clone)]
struct TableRecord {
    tag: [u8; 4],
    checksum: u32,
    offset: u32,
    length: u32,
}

#[derive(Debug, Clone)]
struct ParsedFace {
    sfnt_version: [u8; 4],
    tables: Vec<TableRecord>,
    family_name: Option<String>,
}

/// Returns `true` when `target_in_prefix` targets the staged system CJK font
/// collection `drive_c/windows/Fonts/umeshu_cjk.ttc` (case-insensitive).
pub(crate) fn is_compat_cjk_font_target(target_in_prefix: &str) -> bool {
    let normalized = target_in_prefix.replace('\\', "/");
    let trimmed = normalized.trim_start_matches("./").trim_start_matches('/');
    trimmed.eq_ignore_ascii_case("drive_c/windows/fonts/umeshu_cjk.ttc")
}

/// Ensure a cached compatibility `.ttc` with Windows/Unity fallback alias faces
/// exists for `source`, returning its path.
///
/// Returns `Ok(None)` if `source` is not a recognized TrueType/OpenType/TTC
/// font or already provides all compatibility family names, allowing callers to
/// fall back to staging `source` directly.
pub fn ensure_compat_cjk_ttc(prefix: &Path, source: &Path) -> io::Result<Option<PathBuf>> {
    let src_meta = fs::metadata(source)?;
    if !src_meta.is_file() {
        return Ok(None);
    }
    let src_len = src_meta.len();
    if src_len < 12 || src_len > u64::from(u32::MAX) {
        return Ok(None);
    }

    let cache_dir = resolve_cache_dir(prefix);
    let cache_name = format!(
        "umeshu_cjk_compat_{:016x}.ttc",
        cache_key(source, &src_meta)
    );
    let cached_path = cache_dir.join(&cache_name);

    // Fast path: reuse an existing cached file without re-reading the source font.
    if let Ok(meta) = fs::symlink_metadata(&cached_path)
        && meta.is_file()
        && meta.len() > src_len
    {
        return Ok(Some(cached_path));
    }

    let mut src_file = File::open(source)?;
    let Some(faces) = parse_font_faces(&mut src_file, src_len)? else {
        return Ok(None);
    };
    let aliases = select_missing_aliases(&faces);
    if aliases.is_empty() {
        return Ok(None);
    }

    fs::create_dir_all(&cache_dir)?;
    reject_link(&cache_dir)?;

    let tmp_name = format!(
        ".{cache_name}.tmp-{}-{}",
        std::process::id(),
        TMP_COUNTER.fetch_add(1, Ordering::Relaxed)
    );
    let tmp_path = cache_dir.join(tmp_name);

    let write_res = (|| -> io::Result<()> {
        let out_file = File::create(&tmp_path)?;
        let mut writer = BufWriter::with_capacity(64 * 1024, out_file);
        write_compat_ttc(&mut src_file, src_len, &faces, &aliases, &mut writer)?;
        writer.flush()?;
        Ok(())
    })();

    if let Err(err) = write_res {
        let _ = fs::remove_file(&tmp_path);
        return Err(err);
    }

    if let Err(err) = fs::rename(&tmp_path, &cached_path) {
        let _ = fs::remove_file(&tmp_path);
        return Err(err);
    }

    prune_obsolete_cache_files(&cache_dir, &cache_name);
    Ok(Some(cached_path))
}

/// Place the shared cache beside `prefixes/` (`<umeshu_root>/font-cache`) when
/// `prefix` lives inside a managed `prefixes/` directory so all games share one
/// cached file without polluting `PrefixStore::list_prefixes()`. Otherwise keep
/// it inside `prefix/.umeshu-font-cache`.
fn resolve_cache_dir(prefix: &Path) -> PathBuf {
    if let Some(parent) = prefix.parent()
        && parent
            .file_name()
            .is_some_and(|name| name.eq_ignore_ascii_case("prefixes"))
        && let Some(root) = parent.parent()
    {
        return root.join("font-cache");
    }
    prefix.join(".umeshu-font-cache")
}

fn cache_key(source: &Path, meta: &fs::Metadata) -> u64 {
    let mut hasher = DefaultHasher::new();
    CACHE_SCHEMA_VERSION.hash(&mut hasher);
    source.hash(&mut hasher);
    meta.len().hash(&mut hasher);
    if let Ok(modified) = meta.modified()
        && let Ok(dur) = modified.duration_since(UNIX_EPOCH)
    {
        dur.as_secs().hash(&mut hasher);
        dur.subsec_nanos().hash(&mut hasher);
    }
    for (alias, region) in COMPAT_ALIASES {
        alias.hash(&mut hasher);
        (*region as u8).hash(&mut hasher);
    }
    hasher.finish()
}

fn prune_obsolete_cache_files(cache_dir: &Path, keep_name: &str) {
    let Ok(entries) = fs::read_dir(cache_dir) else {
        return;
    };
    for entry in entries.flatten() {
        let name = entry.file_name();
        let Some(name_str) = name.to_str() else {
            continue;
        };
        if name_str.starts_with("umeshu_cjk_compat_")
            && name_str.ends_with(".ttc")
            && name_str != keep_name
        {
            let _ = fs::remove_file(entry.path());
        }
    }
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

fn is_supported_sfnt_version(tag: [u8; 4]) -> bool {
    tag == SFNT_TRUETYPE || tag == SFNT_OPENTYPE_CFF || tag == SFNT_APPLE_TRUE
}

fn parse_font_faces(file: &mut File, file_len: u64) -> io::Result<Option<Vec<ParsedFace>>> {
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

fn read_family_name(file: &mut File, offset: u32, length: u32) -> io::Result<Option<String>> {
    // Cap name table read to 1 MiB to guard against hostile inputs.
    if !(6..=1024 * 1024).contains(&length) {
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

        let (priority, decoded) = if matches!(platform, 0 | 3) && str_len % 2 == 0 {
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

fn matches_region(family_lower: &str, region: AliasRegion) -> bool {
    match region {
        AliasRegion::Sc => {
            family_lower.ends_with(" sc")
                || family_lower.contains(" sc ")
                || family_lower.contains("hans")
                || family_lower.contains("simplified")
                || family_lower.contains("yahei")
                || family_lower.contains("simsun")
                || family_lower.contains("simhei")
                || family_lower.contains("heiti sc")
                || family_lower.contains("pingfang sc")
        }
        AliasRegion::Jp => {
            family_lower.ends_with(" jp")
                || family_lower.contains(" jp ")
                || family_lower.contains("hiragino")
                || family_lower.contains("gothic")
                || family_lower.contains("mincho")
                || family_lower.contains("meiryo")
                || family_lower.contains("japanese")
        }
        AliasRegion::Tc => {
            family_lower.ends_with(" tc")
                || family_lower.contains(" tc ")
                || family_lower.ends_with(" hk")
                || family_lower.contains(" hk ")
                || family_lower.contains("hant")
                || family_lower.contains("traditional")
                || family_lower.contains("jhenghei")
                || family_lower.contains("mingliu")
                || family_lower.contains("pingfang tc")
        }
        AliasRegion::Kr => {
            family_lower.ends_with(" kr")
                || family_lower.contains(" kr ")
                || family_lower.contains("korean")
                || family_lower.contains("hangul")
                || family_lower.contains("malgun")
                || family_lower.contains("gulim")
        }
    }
}

fn pick_template_face(faces: &[ParsedFace], region: AliasRegion) -> usize {
    let find_region = |target: AliasRegion| {
        faces.iter().position(|face| {
            face.family_name
                .as_deref()
                .is_some_and(|name| matches_region(&name.to_ascii_lowercase(), target))
        })
    };
    let order: &[AliasRegion] = match region {
        AliasRegion::Sc => &[AliasRegion::Sc, AliasRegion::Jp],
        AliasRegion::Jp => &[AliasRegion::Jp, AliasRegion::Sc],
        AliasRegion::Tc => &[AliasRegion::Tc, AliasRegion::Sc, AliasRegion::Jp],
        AliasRegion::Kr => &[AliasRegion::Kr, AliasRegion::Sc, AliasRegion::Jp],
    };
    order.iter().find_map(|&r| find_region(r)).unwrap_or(0)
}

fn select_missing_aliases(faces: &[ParsedFace]) -> Vec<(&'static str, usize)> {
    let existing: HashSet<String> = faces
        .iter()
        .filter_map(|f| f.family_name.as_deref())
        .map(|name| name.trim().to_ascii_lowercase())
        .collect();

    COMPAT_ALIASES
        .iter()
        .filter(|(alias, _)| !existing.contains(&alias.to_ascii_lowercase()))
        .map(|&(alias, region)| (alias, pick_template_face(faces, region)))
        .collect()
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

/// Build a valid OpenType Format 0 `name` table for an alias face with both
/// Macintosh Roman (platform 1, encoding 0, language 0) and Windows Unicode BMP
/// (platform 3, encoding 1, language 0x0409) records in strictly ascending
/// `(platformID, encodingID, languageID, nameID)` order.
fn build_name_table(family: &str) -> Vec<u8> {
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
    // Platform 1 (Macintosh), Encoding 0 (Roman), Language 0 (English)
    for (name_id, text) in entries {
        records.push((1, 0, 0, name_id, text.as_bytes().to_vec()));
    }
    // Platform 3 (Windows), Encoding 1 (Unicode BMP), Language 0x0409 (en-US)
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
    out.extend_from_slice(&0u16.to_be_bytes()); // format 0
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

fn opentype_checksum(data: &[u8]) -> u32 {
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

fn align4(n: usize) -> usize {
    (n + 3) & !3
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

fn write_sfnt_directory<W: Write>(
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

fn write_compat_ttc<W: Write>(
    src_file: &mut File,
    src_len: u64,
    orig_faces: &[ParsedFace],
    aliases: &[(&str, usize)],
    writer: &mut W,
) -> io::Result<()> {
    // 1. Build synthesized `name` tables for each alias face.
    let alias_name_tables: Vec<(Vec<u8>, u32)> = aliases
        .iter()
        .map(|(alias, _)| {
            let bytes = build_name_table(alias);
            let checksum = opentype_checksum(&bytes);
            (bytes, checksum)
        })
        .collect();

    // 2. Compute exact section layout:
    //    [TTC v1.0 header]
    //    [SFNT OffsetTables + TableRecords for all orig_faces + aliases]
    //    [Synthesized alias `name` tables (4-byte aligned)]
    //    [Original source file bytes verbatim (4-byte aligned)]
    let total_faces = orig_faces.len() + aliases.len();
    let ttc_header_len = 12 + total_faces * 4;

    let mut face_offsets: Vec<u32> = Vec::with_capacity(total_faces);
    let mut cursor = ttc_header_len;
    for face in orig_faces {
        face_offsets.push(cursor as u32);
        cursor += 12 + face.tables.len() * 16;
    }
    let mut alias_table_counts: Vec<usize> = Vec::with_capacity(aliases.len());
    for &(_, template_idx) in aliases {
        let template = &orig_faces[template_idx];
        let has_name = template.tables.iter().any(|r| r.tag == NAME_TAG);
        let count = template.tables.len() + usize::from(!has_name);
        alias_table_counts.push(count);
        face_offsets.push(cursor as u32);
        cursor += 12 + count * 16;
    }

    let mut alias_name_offsets: Vec<u32> = Vec::with_capacity(aliases.len());
    for (bytes, _) in &alias_name_tables {
        cursor = align4(cursor);
        alias_name_offsets.push(cursor as u32);
        cursor += align4(bytes.len());
    }

    let raw_payload_offset = align4(cursor);
    let total_output_len = (raw_payload_offset as u64)
        .checked_add(src_len)
        .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidData, "font size overflow"))?;
    if total_output_len > u64::from(u32::MAX) {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "synthesized TTC exceeds 4 GiB OpenType offset limit",
        ));
    }
    let payload_shift = raw_payload_offset as u32;

    // 3. Write TTC v1.0 header.
    writer.write_all(&TTC_MAGIC)?;
    writer.write_all(&1u16.to_be_bytes())?; // majorVersion = 1
    writer.write_all(&0u16.to_be_bytes())?; // minorVersion = 0
    writer.write_all(&(total_faces as u32).to_be_bytes())?;
    for off in &face_offsets {
        writer.write_all(&off.to_be_bytes())?;
    }

    // 4. Write original faces' SFNT directories (offsets shifted by payload_shift).
    for face in orig_faces {
        let shifted: Vec<TableRecord> = face
            .tables
            .iter()
            .map(|r| TableRecord {
                tag: r.tag,
                checksum: r.checksum,
                offset: r.offset + payload_shift,
                length: r.length,
            })
            .collect();
        write_sfnt_directory(writer, face.sfnt_version, &shifted)?;
    }

    // 5. Write alias faces' SFNT directories (sharing all tables except `name`).
    for (idx, &(_, template_idx)) in aliases.iter().enumerate() {
        let template = &orig_faces[template_idx];
        let (name_bytes, name_checksum) = &alias_name_tables[idx];
        let name_rec = TableRecord {
            tag: NAME_TAG,
            checksum: *name_checksum,
            offset: alias_name_offsets[idx],
            length: name_bytes.len() as u32,
        };
        let mut records: Vec<TableRecord> = Vec::with_capacity(alias_table_counts[idx]);
        let mut replaced = false;
        for r in &template.tables {
            if r.tag == NAME_TAG {
                records.push(name_rec.clone());
                replaced = true;
            } else {
                records.push(TableRecord {
                    tag: r.tag,
                    checksum: r.checksum,
                    offset: r.offset + payload_shift,
                    length: r.length,
                });
            }
        }
        if !replaced {
            records.push(name_rec);
            records.sort_by_key(|r| r.tag);
        }
        write_sfnt_directory(writer, template.sfnt_version, &records)?;
    }

    // 6. Write synthesized alias `name` tables (4-byte padded).
    let zero_pad = [0u8; 3];
    for (bytes, _) in &alias_name_tables {
        writer.write_all(bytes)?;
        let pad = align4(bytes.len()) - bytes.len();
        if pad > 0 {
            writer.write_all(&zero_pad[..pad])?;
        }
    }

    // 7. Stream-copy the original source font verbatim at raw_payload_offset.
    src_file.seek(SeekFrom::Start(0))?;
    let copied = io::copy(src_file, writer)?;
    if copied != src_len {
        return Err(io::Error::new(
            io::ErrorKind::UnexpectedEof,
            "source font changed while synthesizing compat TTC",
        ));
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::paths::delete_tree;

    struct TempDir(PathBuf);

    impl TempDir {
        fn new(label: &str) -> Self {
            let base = std::env::temp_dir().canonicalize().unwrap();
            let dir = base.join(format!(
                "umeshu-font-aliases-{label}-{}-{}",
                std::process::id(),
                TMP_COUNTER.fetch_add(1, Ordering::Relaxed)
            ));
            fs::create_dir_all(&dir).unwrap();
            Self(dir)
        }
    }

    impl Drop for TempDir {
        fn drop(&mut self) {
            let _ = delete_tree(&self.0);
        }
    }

    /// Build a minimal valid single-face TrueType SFNT with `head` + `name` tables.
    fn make_synthetic_ttf(family: &str) -> Vec<u8> {
        let head = vec![0xAAu8; 54];
        let name = build_name_table(family);

        let dir_len = 12 + 2 * 16;
        let head_off = align4(dir_len);
        let name_off = align4(head_off + head.len());

        let records = [
            TableRecord {
                tag: *b"head",
                checksum: opentype_checksum(&head),
                offset: head_off as u32,
                length: head.len() as u32,
            },
            TableRecord {
                tag: NAME_TAG,
                checksum: opentype_checksum(&name),
                offset: name_off as u32,
                length: name.len() as u32,
            },
        ];

        let mut out = Vec::new();
        write_sfnt_directory(&mut out, SFNT_TRUETYPE, &records).unwrap();
        out.resize(head_off, 0);
        out.extend_from_slice(&head);
        out.resize(name_off, 0);
        out.extend_from_slice(&name);
        out
    }

    /// Build a minimal multi-face OpenType CFF TTC sharing a `CFF ` table.
    fn make_synthetic_ttc(families: &[&str]) -> Vec<u8> {
        let cff_payload = b"SYNTHETIC-CFF-GLYPHS-12345678".to_vec();
        let names: Vec<Vec<u8>> = families.iter().map(|f| build_name_table(f)).collect();

        let ttc_hdr_len = 12 + families.len() * 4;
        let mut face_offs = Vec::new();
        let mut cur = ttc_hdr_len;
        for _ in families {
            face_offs.push(cur as u32);
            cur += 12 + 2 * 16;
        }
        let cff_off = align4(cur);
        cur = align4(cff_off + cff_payload.len());
        let mut name_offs = Vec::new();
        for n in &names {
            name_offs.push(cur as u32);
            cur = align4(cur + n.len());
        }

        let mut out = Vec::new();
        out.extend_from_slice(&TTC_MAGIC);
        out.extend_from_slice(&1u16.to_be_bytes());
        out.extend_from_slice(&0u16.to_be_bytes());
        out.extend_from_slice(&(families.len() as u32).to_be_bytes());
        for off in &face_offs {
            out.extend_from_slice(&off.to_be_bytes());
        }
        for (i, n) in names.iter().enumerate() {
            let recs = [
                TableRecord {
                    tag: *b"CFF ",
                    checksum: opentype_checksum(&cff_payload),
                    offset: cff_off as u32,
                    length: cff_payload.len() as u32,
                },
                TableRecord {
                    tag: NAME_TAG,
                    checksum: opentype_checksum(n),
                    offset: name_offs[i],
                    length: n.len() as u32,
                },
            ];
            write_sfnt_directory(&mut out, SFNT_OPENTYPE_CFF, &recs).unwrap();
        }
        out.resize(cff_off, 0);
        out.extend_from_slice(&cff_payload);
        for (i, n) in names.iter().enumerate() {
            out.resize(name_offs[i] as usize, 0);
            out.extend_from_slice(n);
        }
        out
    }

    #[test]
    fn synthesizes_compat_ttc_from_multi_face_cjk_ttc_and_shares_cache_outside_prefixes() {
        let tmp = TempDir::new("ttc");
        let umeshu_root = tmp.0.join("umeshu");
        let prefix = umeshu_root.join("prefixes/game1");
        fs::create_dir_all(&prefix).unwrap();

        let src = tmp.0.join("NotoSansCJK-Regular.ttc");
        let raw = make_synthetic_ttc(&[
            "Noto Sans CJK JP",
            "Noto Sans CJK KR",
            "Noto Sans CJK SC",
            "Noto Sans CJK TC",
        ]);
        fs::write(&src, &raw).unwrap();

        let cached = ensure_compat_cjk_ttc(&prefix, &src)
            .unwrap()
            .expect("expected synthesized compat TTC");
        assert!(cached.starts_with(umeshu_root.join("font-cache")));
        assert!(!cached.starts_with(umeshu_root.join("prefixes")));

        // Parse synthesized TTC back and verify original + alias faces + checksums.
        let mut f = File::open(&cached).unwrap();
        let len = f.metadata().unwrap().len();
        let faces = parse_font_faces(&mut f, len).unwrap().expect("valid TTC");
        assert_eq!(faces.len(), 4 + COMPAT_ALIASES.len());

        let families: Vec<&str> = faces
            .iter()
            .map(|face| face.family_name.as_deref().unwrap())
            .collect();
        assert_eq!(
            &families[..4],
            &[
                "Noto Sans CJK JP",
                "Noto Sans CJK KR",
                "Noto Sans CJK SC",
                "Noto Sans CJK TC",
            ]
        );
        for (alias, _) in COMPAT_ALIASES {
            assert!(
                families.contains(alias),
                "missing synthesized alias face: {alias}"
            );
        }

        // Verify every face's tables are sorted, in-bounds, and match exact OpenType checksums.
        let all_bytes = fs::read(&cached).unwrap();
        for face in &faces {
            assert_eq!(face.sfnt_version, SFNT_OPENTYPE_CFF);
            assert!(face.tables.windows(2).all(|w| w[0].tag < w[1].tag));
            for rec in &face.tables {
                let start = rec.offset as usize;
                let end = start + rec.length as usize;
                assert!(end <= all_bytes.len());
                assert_eq!(opentype_checksum(&all_bytes[start..end]), rec.checksum);
            }
        }

        // Second call hits cache without rewriting (same inode / mtime).
        let cached_again = ensure_compat_cjk_ttc(&prefix, &src).unwrap().unwrap();
        assert_eq!(cached_again, cached);
    }

    #[test]
    fn wraps_single_face_ttf_into_valid_ttc_with_aliases() {
        let tmp = TempDir::new("ttf");
        let prefix = tmp.0.join("standalone-prefix");
        fs::create_dir_all(&prefix).unwrap();

        let src = tmp.0.join("DroidSansFallback.ttf");
        fs::write(&src, make_synthetic_ttf("Droid Sans Fallback")).unwrap();

        let cached = ensure_compat_cjk_ttc(&prefix, &src)
            .unwrap()
            .expect("expected wrapped TTC");
        assert!(cached.starts_with(prefix.join(".umeshu-font-cache")));

        let mut f = File::open(&cached).unwrap();
        let len = f.metadata().unwrap().len();
        let faces = parse_font_faces(&mut f, len).unwrap().expect("valid TTC");
        assert_eq!(faces.len(), 1 + COMPAT_ALIASES.len());
        assert_eq!(faces[0].family_name.as_deref(), Some("Droid Sans Fallback"));
        assert!(
            faces
                .iter()
                .any(|face| face.family_name.as_deref() == Some("Arial"))
        );
        assert!(
            faces
                .iter()
                .any(|face| face.family_name.as_deref() == Some("Microsoft YaHei"))
        );
        assert!(
            faces
                .iter()
                .any(|face| face.family_name.as_deref() == Some("MS Gothic"))
        );
    }

    #[test]
    fn returns_none_for_non_sfnt_files_so_staging_falls_back_cleanly() {
        let tmp = TempDir::new("invalid");
        let prefix = tmp.0.join("prefix");
        fs::create_dir_all(&prefix).unwrap();

        let src = tmp.0.join("fake.ttc");
        fs::write(&src, b"not-a-real-font-file").unwrap();
        assert_eq!(ensure_compat_cjk_ttc(&prefix, &src).unwrap(), None);
    }
}
