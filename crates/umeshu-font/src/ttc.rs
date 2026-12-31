//! Synthesize lightweight OpenType TrueType Collection (`.ttc`) font aliases
//! for Windows and Unity OS font fallback lookups.
//!
//! Because all faces in a `.ttc` share glyph tables (`CFF `, `glyf`, `cmap`,
//! `hmtx`, `GSUB`, `GPOS`, etc.) by file offset, appending virtual alias faces
//! from [`crate::catalog::COMPAT_TTC_ALIASES`] with freshly generated `name`
//! tables and coverage-checked OS/2 slices preserves every original face
//! untouched. The synthesized collection is cached once in a shared directory
//! across prefixes and symlinked into each Wine prefix.

use crate::catalog::{COMPAT_TTC_ALIASES, CompatAlias, missing_with_coverage};
use crate::sfnt::{
    Coverage, NAME_TAG, OS2_TAG, ParsedFace, TTC_MAGIC, TableRecord, align4, build_name_table,
    opentype_checksum, parse_font_faces, write_sfnt_directory,
};
use std::fs::{self, File};
use std::hash::{DefaultHasher, Hash, Hasher};
use std::io::{self, BufWriter, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::UNIX_EPOCH;

const CACHE_SCHEMA_VERSION: &str = "v2";

static TMP_COUNTER: AtomicU64 = AtomicU64::new(0);

/// Returns `true` when `target_in_prefix` targets the staged system CJK font
/// collection `drive_c/windows/Fonts/umeshu_cjk.ttc` (case-insensitive).
pub fn is_compat_cjk_font_target(target_in_prefix: &str) -> bool {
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
    let coverage = faces
        .iter()
        .map(|face| Coverage::read(&mut src_file, face))
        .collect::<io::Result<Vec<_>>>()?;
    let aliases = missing_with_coverage(&faces, &coverage);
    if aliases.is_empty() {
        return Ok(None);
    }

    fs::create_dir_all(&cache_dir)?;
    if fs::symlink_metadata(&cache_dir)?.file_type().is_symlink() {
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            format!(
                "font cache directory cannot be a symlink: {}",
                cache_dir.display()
            ),
        ));
    }

    let tmp_name = format!(
        ".{cache_name}.tmp-{}-{}",
        std::process::id(),
        TMP_COUNTER.fetch_add(1, Ordering::Relaxed)
    );
    let tmp_path = cache_dir.join(tmp_name);

    let write_res = (|| -> io::Result<()> {
        let out_file = File::create(&tmp_path)?;
        let mut writer = BufWriter::with_capacity(64 * 1024, out_file);
        write_compat_ttc(
            &mut src_file,
            src_len,
            &faces,
            &aliases,
            &coverage,
            &mut writer,
        )?;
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
    COMPAT_TTC_ALIASES.hash(&mut hasher);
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

fn write_compat_ttc<W: Write>(
    src_file: &mut File,
    src_len: u64,
    orig_faces: &[ParsedFace],
    aliases: &[(CompatAlias, usize)],
    coverage: &[Coverage],
    writer: &mut W,
) -> io::Result<()> {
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

    let mut payload = Vec::new();
    let mut append_table = |tag, bytes: Vec<u8>| {
        let rec = TableRecord {
            tag,
            offset: (cursor + payload.len()) as u32,
            length: bytes.len() as u32,
            checksum: opentype_checksum(&bytes),
        };
        payload.extend_from_slice(&bytes);
        payload.resize(align4(payload.len()), 0);
        rec
    };
    let replacements: Vec<_> = aliases
        .iter()
        .map(|(alias, i)| {
            let name = append_table(NAME_TAG, build_name_table(alias.family));
            let os2 = coverage[*i]
                .alias_os2(alias.region.page())
                .map(|data| append_table(OS2_TAG, data));
            (name, os2)
        })
        .collect();
    let raw_payload_offset = cursor + payload.len();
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

    writer.write_all(&TTC_MAGIC)?;
    writer.write_all(&1u16.to_be_bytes())?;
    writer.write_all(&0u16.to_be_bytes())?;
    writer.write_all(&(total_faces as u32).to_be_bytes())?;
    for off in &face_offsets {
        writer.write_all(&off.to_be_bytes())?;
    }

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

    for (idx, &(_, template_idx)) in aliases.iter().enumerate() {
        let template = &orig_faces[template_idx];
        let (name_rec, os2) = &replacements[idx];
        let mut records: Vec<TableRecord> = Vec::with_capacity(alias_table_counts[idx]);
        let mut replaced = false;
        for r in &template.tables {
            if r.tag == NAME_TAG {
                records.push(name_rec.clone());
                replaced = true;
            } else if r.tag == OS2_TAG
                && let Some(rec) = os2
            {
                records.push(rec.clone());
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
            records.push(name_rec.clone());
            records.sort_by_key(|r| r.tag);
        }
        write_sfnt_directory(writer, template.sfnt_version, &records)?;
    }

    writer.write_all(&payload)?;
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
    use crate::sfnt::{SFNT_OPENTYPE_CFF, SFNT_TRUETYPE, read_font_families};

    struct TempDir(PathBuf);

    impl TempDir {
        fn new(label: &str) -> Self {
            let base = std::env::temp_dir().canonicalize().unwrap();
            let dir = base.join(format!(
                "umeshu-font-{label}-{}-{}",
                std::process::id(),
                TMP_COUNTER.fetch_add(1, Ordering::Relaxed)
            ));
            fs::create_dir_all(&dir).unwrap();
            Self(dir)
        }
    }

    impl Drop for TempDir {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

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

        assert_eq!(
            read_font_families(&src).unwrap(),
            vec![
                "Noto Sans CJK JP",
                "Noto Sans CJK KR",
                "Noto Sans CJK SC",
                "Noto Sans CJK TC",
            ]
        );

        let cached = ensure_compat_cjk_ttc(&prefix, &src)
            .unwrap()
            .expect("expected synthesized compat TTC");
        assert!(cached.starts_with(umeshu_root.join("font-cache")));
        assert!(!cached.starts_with(umeshu_root.join("prefixes")));

        let mut f = File::open(&cached).unwrap();
        let len = f.metadata().unwrap().len();
        let faces = parse_font_faces(&mut f, len).unwrap().expect("valid TTC");
        assert_eq!(faces.len(), 4 + COMPAT_TTC_ALIASES.len());

        let families = read_font_families(&cached).unwrap();
        assert_eq!(
            &families[..4],
            &[
                "Noto Sans CJK JP",
                "Noto Sans CJK KR",
                "Noto Sans CJK SC",
                "Noto Sans CJK TC",
            ]
        );
        for alias in COMPAT_TTC_ALIASES {
            assert!(
                families.iter().any(|fam| fam == alias.family),
                "missing synthesized alias face: {}",
                alias.family
            );
        }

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

        let families = read_font_families(&cached).unwrap();
        assert_eq!(families.len(), 1 + COMPAT_TTC_ALIASES.len());
        assert_eq!(families[0], "Droid Sans Fallback");
        assert!(families.iter().any(|f| f == "Arial"));
        assert!(families.iter().any(|f| f == "Microsoft YaHei"));
        assert!(families.iter().any(|f| f == "MS Gothic"));
    }

    #[test]
    fn returns_none_for_non_sfnt_files_so_staging_falls_back_cleanly() {
        let tmp = TempDir::new("invalid");
        let prefix = tmp.0.join("prefix");
        fs::create_dir_all(&prefix).unwrap();

        let src = tmp.0.join("fake.ttc");
        fs::write(&src, b"not-a-real-font-file").unwrap();
        assert_eq!(ensure_compat_cjk_ttc(&prefix, &src).unwrap(), None);
        assert!(read_font_families(&src).unwrap().is_empty());
    }

    #[test]
    fn alias_pages_and_checksums_preserve_source_tables() {
        use crate::sfnt::{BIG5, GBK, JIS};
        let tmp = TempDir::new("coverage");
        let src = tmp.0.join("source.ttf");
        let mut os2 = vec![0; 96];
        os2[1] = 4;
        os2[81] = 1;
        os2[82] = 0x80;
        let mut chars: Vec<_> = "あいアカ日本語中国汉语简体中國漢語繁體".chars().collect();
        chars.sort();
        chars.dedup();
        let count = chars.len() as u32;
        let mut cmap: Vec<u8> = [0u16, 1, 3, 10, 0, 12, 12, 0]
            .into_iter()
            .flat_map(u16::to_be_bytes)
            .collect();
        for word in [16 + 12 * count, 0, count] {
            cmap.extend(word.to_be_bytes());
        }
        for c in chars {
            for word in [c as u32, c as u32, 1] {
                cmap.extend(word.to_be_bytes());
            }
        }
        let mut raw = Vec::new();
        let recs = [
            TableRecord {
                tag: OS2_TAG,
                offset: 44,
                length: 96,
                checksum: opentype_checksum(&os2),
            },
            TableRecord {
                tag: *b"cmap",
                offset: 140,
                length: cmap.len() as u32,
                checksum: opentype_checksum(&cmap),
            },
        ];
        write_sfnt_directory(&mut raw, SFNT_TRUETYPE, &recs).unwrap();
        raw.extend(&os2);
        raw.extend(&cmap);
        fs::write(&src, &raw).unwrap();
        let path = ensure_compat_cjk_ttc(&tmp.0, &src).unwrap().unwrap();
        let bytes = fs::read(&path).unwrap();
        assert!(bytes.ends_with(&raw));
        assert_eq!(fs::read(&src).unwrap(), raw);
        let mut file = File::open(&path).unwrap();
        let faces = parse_font_faces(&mut file, bytes.len() as u64)
            .unwrap()
            .unwrap();
        for face in &faces {
            let bit = match face.family_name.as_deref() {
                Some("MS Gothic") => JIS,
                Some("SimSun") => GBK,
                Some("MingLiU") => BIG5,
                None | Some("Gulim") => 0,
                _ => continue,
            };
            let c = Coverage::read(&mut file, face).unwrap();
            assert_eq!(c.pages, [1 | bit, 0x80000000]);
            let rec = face.tables.iter().find(|t| t.tag == OS2_TAG).unwrap();
            let off = rec.offset as usize;
            let mut expected = os2.clone();
            expected[78..82].copy_from_slice(&(1 | bit).to_be_bytes());
            assert_eq!(&bytes[off..off + 96], &expected);
            assert_eq!(rec.checksum, opentype_checksum(&expected));
            assert_eq!(rec.offset % 4, 0);
        }
    }
}
