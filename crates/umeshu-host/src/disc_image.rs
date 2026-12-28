//! Read-only ISO9660 and Joliet CD-ROMs for a locked desktop Wine prefix.

use crate::paths::{delete_tree, ensure_symlink, location, reject_link, resolve_target_in_prefix};
use crate::wine_registry;
use std::collections::HashSet;
use std::fs::{self, File, Permissions};
use std::hash::{DefaultHasher, Hasher};
use std::io::{self, BufReader, Read, Seek, SeekFrom, Write};
use std::os::unix::fs::PermissionsExt;
use std::path::{Component, Path};
use umeshu_launch::{RegistryEntry, RegistryValue};

const BLOCK: usize = 2048;
const DISC_CACHE: &str = ".umeshu-discs";

fn invalid(message: &'static str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message)
}

#[derive(Clone, Copy)]
struct Extent {
    lba: u32,
    size: u32,
    unit: u8,
    gap: u8,
}

impl Extent {
    fn from_record(record: &[u8]) -> io::Result<Self> {
        if record.len() < 34
            || record[0] as usize != record.len()
            || record[32] == 0
            || 33 + record[32] as usize > record.len()
        {
            return Err(invalid("invalid ISO directory record"));
        }
        if record[26] == 0 && record[27] != 0 {
            return Err(invalid("invalid ISO interleave size"));
        }
        let start = u32::from_le_bytes(record[2..6].try_into().unwrap());
        Ok(Self {
            lba: start
                .checked_add(u32::from(record[1]))
                .ok_or(invalid("invalid ISO extent"))?,
            size: u32::from_le_bytes(record[10..14].try_into().unwrap()),
            unit: record[26],
            gap: record[27],
        })
    }

    fn block(self, index: u32) -> u64 {
        let gaps = index.checked_div(u32::from(self.unit)).unwrap_or(0);
        u64::from(self.lba) + u64::from(index) + u64::from(gaps) * u64::from(self.gap)
    }
}

struct Image {
    file: BufReader<File>,
    sector: u64,
    offset: u64,
    blocks: u64,
    next_block: Option<u64>,
}

impl Image {
    fn probe(file: File) -> io::Result<(Self, Extent, bool)> {
        let len = file.metadata()?.len();
        let mut image = Self {
            file: BufReader::new(file),
            sector: 0,
            offset: 0,
            blocks: 0,
            next_block: None,
        };
        let mut buf = [0; BLOCK];
        for (sector, offset) in [(2048, 0), (2352, 16), (2352, 24)] {
            image.next_block = None;
            image.sector = sector;
            image.offset = offset;
            image.blocks = len / sector;
            let mut primary = None;
            let mut joliet = None;
            for lba in 16..(16 + 128).min(image.blocks) {
                image.read_block(lba, &mut buf)?;
                if &buf[1..6] != b"CD001" || buf[6] != 1 {
                    break;
                }
                match buf[0] {
                    1 | 2 => {
                        let level = match &buf[88..91] {
                            b"%/@" => 1,
                            b"%/C" => 2,
                            b"%/E" => 3,
                            _ => 0,
                        };
                        if buf[0] == 2 && level == 0 {
                            continue;
                        }
                        if u16::from_le_bytes([buf[128], buf[129]]) != BLOCK as u16 {
                            return Err(invalid("unsupported ISO logical block size"));
                        }
                        let end = 156 + buf[156] as usize;
                        let root = Extent::from_record(&buf[156..end])?;
                        if buf[0] == 1 {
                            primary = Some(root);
                        } else if joliet.is_none_or(|(best, _)| level > best) {
                            joliet = Some((level, root));
                        }
                    }
                    255 => break,
                    _ => {}
                }
            }
            if let Some(root) = primary {
                let selected = joliet.map_or(root, |(_, r)| r);
                return Ok((image, selected, joliet.is_some()));
            }
        }
        Err(invalid("ISO9660 primary volume descriptor not found"))
    }

    fn read_block(&mut self, lba: u64, out: &mut [u8]) -> io::Result<()> {
        if lba >= self.blocks {
            return Err(invalid("ISO extent exceeds the image"));
        }
        if self.next_block == Some(lba) {
            self.file
                .seek_relative((self.sector - BLOCK as u64) as i64)?;
        } else {
            self.file
                .seek(SeekFrom::Start(lba * self.sector + self.offset))?;
        }
        self.file.read_exact(out)?;
        self.next_block = (out.len() == BLOCK).then_some(lba + 1);
        Ok(())
    }

    fn copy_extent(&mut self, extent: Extent, out: &mut File) -> io::Result<()> {
        let mut remaining = u64::from(extent.size);
        if self.sector == BLOCK as u64 && extent.gap == 0 {
            self.next_block = None;
            self.file
                .seek(SeekFrom::Start(u64::from(extent.lba) * self.sector))?;
            if io::copy(&mut (&mut self.file).take(remaining), out)? != remaining {
                return Err(invalid("truncated ISO file"));
            }
        } else {
            let mut buf = [0; BLOCK];
            let mut block = 0;
            while remaining > 0 {
                let n = remaining.min(BLOCK as u64) as usize;
                self.read_block(extent.block(block), &mut buf[..n])?;
                out.write_all(&buf[..n])?;
                remaining -= n as u64;
                block += 1;
            }
        }
        Ok(())
    }
}

fn filename(bytes: &[u8], joliet: bool) -> io::Result<String> {
    let name = if joliet {
        if !bytes.len().is_multiple_of(2) {
            return Err(invalid("invalid Joliet identifier"));
        }
        let units: Vec<_> = bytes
            .chunks_exact(2)
            .map(|c| u16::from_be_bytes([c[0], c[1]]))
            .collect();
        String::from_utf16(&units).map_err(|_| invalid("invalid Joliet identifier"))?
    } else {
        std::str::from_utf8(bytes)
            .map_err(|_| invalid("invalid ISO identifier"))?
            .to_owned()
    };
    let name = match name.rsplit_once(';') {
        Some((stem, version))
            if !version.is_empty() && version.bytes().all(|c| c.is_ascii_digit()) =>
        {
            stem
        }
        _ => &name,
    };
    let name = name.strip_suffix('.').unwrap_or(name);
    if name.is_empty()
        || name.ends_with(['.', ' '])
        || name.contains(['/', '\\', ':'])
        || name.chars().any(char::is_control)
    {
        return Err(invalid("unsafe ISO file name"));
    }
    Ok(name.to_owned())
}

struct Extraction {
    seen_dirs: HashSet<u32>,
    bytes_left: u64,
    entries_left: usize,
    joliet: bool,
}

impl Extraction {
    fn directory(
        &mut self,
        image: &mut Image,
        dir: Extent,
        path: &Path,
        depth: usize,
    ) -> io::Result<()> {
        if depth > 64 || !self.seen_dirs.insert(dir.lba) {
            return Err(invalid("repeated or deeply nested ISO directory"));
        }
        self.charge(image, dir)?;
        let mut names = HashSet::new();
        let mut continued: Option<(String, File)> = None;
        let mut buf = [0; BLOCK];
        for block in 0..dir.size.div_ceil(BLOCK as u32) {
            image.read_block(dir.block(block), &mut buf)?;
            let length = (dir.size - block * BLOCK as u32).min(BLOCK as u32) as usize;
            let mut records = &buf[..length];
            while let Some(&size) = records.first() {
                if size == 0 {
                    break;
                }
                let (record, rest) = records
                    .split_at_checked(size as usize)
                    .ok_or(invalid("split ISO directory record"))?;
                records = rest;
                let extent = Extent::from_record(record)?;
                let id = &record[33..33 + record[32] as usize];
                if id == [0] || id == [1] {
                    continue;
                }
                self.entries_left = self
                    .entries_left
                    .checked_sub(1)
                    .ok_or(invalid("too many ISO entries"))?;
                let name = filename(id, self.joliet)?;
                let is_dir = record[25] & 2 != 0;
                let more = record[25] & 0x80 != 0;
                let mut out = if let Some((previous, out)) = continued.take() {
                    if previous != name || is_dir {
                        return Err(invalid("invalid continued ISO file"));
                    }
                    out
                } else {
                    if !names.insert(name.to_lowercase()) {
                        return Err(invalid("duplicate ISO name"));
                    }
                    let child = path.join(&name);
                    if is_dir {
                        if more {
                            return Err(invalid("invalid continued ISO directory"));
                        }
                        fs::create_dir(&child)?;
                        self.directory(image, extent, &child, depth + 1)?;
                        continue;
                    }
                    File::create_new(child)?
                };
                self.charge(image, extent)?;
                image.copy_extent(extent, &mut out)?;
                if more {
                    continued = Some((name, out));
                } else {
                    out.set_permissions(Permissions::from_mode(0o444))?;
                }
            }
        }
        if continued.is_some() {
            return Err(invalid("incomplete multi-extent ISO file"));
        }
        if depth > 0 {
            fs::set_permissions(path, Permissions::from_mode(0o555))?;
        }
        Ok(())
    }

    fn charge(&mut self, image: &Image, extent: Extent) -> io::Result<()> {
        let blocks = extent.size.div_ceil(BLOCK as u32);
        if blocks != 0 && extent.block(blocks - 1) >= image.blocks {
            return Err(invalid("ISO extent exceeds the image"));
        }
        self.bytes_left = self
            .bytes_left
            .checked_sub(u64::from(extent.size))
            .ok_or(invalid("ISO contents exceed extraction budget"))?;
        Ok(())
    }
}

fn fingerprint(file: &mut File, size: u64) -> io::Result<String> {
    let mut hash = DefaultHasher::new();
    let mut buf = vec![0; 128 * 1024];
    let mut left = size;
    while left > 0 {
        let n = left.min(buf.len() as u64) as usize;
        file.read_exact(&mut buf[..n])?;
        hash.write(&buf[..n]);
        left -= n as u64;
    }
    Ok(format!("iso-v1-{size:x}-{:016x}", hash.finish()))
}

/// Remove only a D: symlink into this prefix's disc cache, retaining extracted images.
/// Returns true if the link was removed. The caller must hold the prefix lock.
pub fn unmount_managed_iso(prefix: &Path) -> io::Result<bool> {
    let drive = resolve_target_in_prefix(prefix, "dosdevices/d:")?;
    match fs::symlink_metadata(&drive) {
        Ok(meta) if !meta.is_symlink() => return Ok(false),
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(false),
        Err(err) => return Err(err),
        Ok(_) => {}
    }
    let cache = resolve_target_in_prefix(prefix, DISC_CACHE)?;
    if cache.is_symlink() {
        return Ok(false);
    }
    // Resolve existing ancestors before applying ".." so a link cannot disguise
    // an escape. location also handles missing components of evicted images.
    let mut target = drive.parent().unwrap().to_owned();
    for component in fs::read_link(&drive)?.components() {
        if component == Component::ParentDir {
            let Ok(resolved) = location(&target) else {
                return Ok(false);
            };
            target = resolved;
            target.pop();
        } else {
            target.push(component);
        }
    }
    let Ok(target) = location(&target) else {
        return Ok(false);
    };
    if target == cache || !target.starts_with(cache) {
        return Ok(false);
    }
    fs::remove_file(drive)?;
    Ok(true)
}

/// Mount an image from `.umeshu-discs` and register Wine drive D as a CD-ROM.
/// The caller must hold the prefix lock and ensure its wineserver has exited.
pub fn mount_iso(prefix: &Path, source: &Path) -> io::Result<()> {
    let mut file = File::open(source)?;
    let before = file.metadata()?;
    if !before.is_file() {
        return Err(invalid("ISO source must be a regular file"));
    }
    let key = fingerprint(&mut file, before.len())?;
    let cache = resolve_target_in_prefix(prefix, &format!("{DISC_CACHE}/{key}"))?;
    reject_link(&cache)?;
    if !cache.is_dir() {
        let (mut image, root, joliet) = Image::probe(file.try_clone()?)?;
        let staging = resolve_target_in_prefix(prefix, &format!("{DISC_CACHE}/.extracting"))?;
        // A previous interrupted preparation may have left this private tree.
        delete_tree(&staging)?;
        fs::create_dir_all(staging.parent().unwrap())?;
        fs::create_dir(&staging)?;
        let result = (|| {
            let mut extraction = Extraction {
                seen_dirs: HashSet::new(),
                bytes_left: image.blocks * BLOCK as u64,
                entries_left: 1_000_000,
                joliet,
            };
            extraction.directory(&mut image, root, &staging, 0)?;
            let after = file.metadata()?;
            if after.len() != before.len() || after.modified()? != before.modified()? {
                return Err(invalid("ISO image changed during preparation"));
            }
            fs::rename(&staging, &cache)?;
            // Mark the root read-only only after rename: macOS 15 rejects renaming a 0o555 dir.
            fs::set_permissions(&cache, Permissions::from_mode(0o555))
        })();
        if let Err(err) = result {
            delete_tree(&staging)?;
            return Err(err);
        }
    }
    let drive = resolve_target_in_prefix(prefix, "dosdevices/d:")?;
    reject_link(&prefix.join("system.reg"))?;
    wine_registry::apply_entries(
        prefix,
        &[RegistryEntry {
            path: r"HKEY_LOCAL_MACHINE\Software\Wine\Drives".into(),
            name: "d:".into(),
            value: RegistryValue::String("cdrom".into()),
        }],
    )?;
    ensure_symlink(&Path::new("..").join(DISC_CACHE).join(key), &drive)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::{MetadataExt, symlink};
    use std::path::PathBuf;
    use std::sync::atomic::{AtomicU32, Ordering};

    struct Temp(PathBuf);
    impl Temp {
        fn new() -> Self {
            static NEXT: AtomicU32 = AtomicU32::new(0);
            let path = std::env::temp_dir().join(format!(
                "umeshu-iso-{}-{}",
                std::process::id(),
                NEXT.fetch_add(1, Ordering::Relaxed)
            ));
            fs::create_dir(&path).unwrap();
            Self(path)
        }
    }
    impl Drop for Temp {
        fn drop(&mut self) {
            delete_tree(&self.0).unwrap();
        }
    }

    fn record(lba: u32, size: u32, name: &[u8], dir: bool) -> Vec<u8> {
        let length = (33 + name.len()).next_multiple_of(2);
        let mut record = vec![0; length];
        record[0] = length as u8;
        record[2..6].copy_from_slice(&lba.to_le_bytes());
        record[6..10].copy_from_slice(&lba.to_be_bytes());
        record[10..14].copy_from_slice(&size.to_le_bytes());
        record[14..18].copy_from_slice(&size.to_be_bytes());
        record[25] = if dir { 2 } else { 0 };
        record[28..32].copy_from_slice(&[1, 0, 0, 1]);
        record[32] = name.len() as u8;
        record[33..33 + name.len()].copy_from_slice(name);
        record
    }

    fn image(joliet: bool, name: &str) -> Vec<u8> {
        let mut img = vec![0; 24 * BLOCK];
        for (idx, kind, lba) in [
            (16, 1, 19),
            (17, if joliet { 2 } else { 255 }, 20),
            (18, 255, 0),
        ] {
            let block = &mut img[idx * BLOCK..(idx + 1) * BLOCK];
            block[0] = kind;
            block[1..6].copy_from_slice(b"CD001");
            block[6] = 1;
            block[80..88].copy_from_slice(&[24, 0, 0, 0, 0, 0, 0, 24]);
            block[128..132].copy_from_slice(&[0, 8, 8, 0]);
            if kind == 2 {
                block[88..91].copy_from_slice(b"%/E");
            }
            block[156..190].copy_from_slice(&record(lba, BLOCK as u32, &[0], true));
        }
        let dir = record(21, BLOCK as u32, b"DATA", true);
        img[19 * BLOCK..19 * BLOCK + dir.len()].copy_from_slice(&dir);
        let dir = record(
            21,
            BLOCK as u32,
            &[0, b'D', 0, b'A', 0, b'T', 0, b'A'],
            true,
        );
        img[20 * BLOCK..20 * BLOCK + dir.len()].copy_from_slice(&dir);
        let id = if joliet {
            name.encode_utf16().flat_map(u16::to_be_bytes).collect()
        } else {
            name.as_bytes().to_vec()
        };
        let file = record(22, (BLOCK + 1) as u32, &id, false);
        img[21 * BLOCK..21 * BLOCK + file.len()].copy_from_slice(&file);
        img[22 * BLOCK..23 * BLOCK].fill(0x61);
        img[23 * BLOCK] = 0x62;
        img
    }

    #[test]
    fn unmount_removes_managed_links_even_after_cache_eviction() {
        let tmp = Temp::new();
        let prefix = &tmp.0;
        let drive = prefix.join("dosdevices/d:");
        fs::create_dir(prefix.join("dosdevices")).unwrap();
        let image = prefix.join(".umeshu-discs/disc");
        for target in [
            PathBuf::from("../.umeshu-discs/disc"),
            image.clone(),
            PathBuf::from("../.umeshu-discs/missing/../disc"),
        ] {
            symlink(target, &drive).unwrap();
            assert!(unmount_managed_iso(prefix).unwrap());
            assert!(!drive.is_symlink());
            assert!(!unmount_managed_iso(prefix).unwrap());
        }
        fs::create_dir_all(&image).unwrap();
        symlink(&image, &drive).unwrap();
        assert!(unmount_managed_iso(prefix).unwrap());
        assert!(image.is_dir());
    }

    #[test]
    fn unmount_preserves_other_mounts_and_non_links() {
        let tmp = Temp::new();
        let prefix = &tmp.0;
        let drive = prefix.join("dosdevices/d:");
        assert!(!unmount_managed_iso(prefix).unwrap());
        fs::create_dir(prefix.join("dosdevices")).unwrap();
        fs::write(&drive, b"keep").unwrap();
        assert!(!unmount_managed_iso(prefix).unwrap());
        assert_eq!(fs::read(&drive).unwrap(), b"keep");
        fs::remove_file(&drive).unwrap();

        let cache = prefix.join(".umeshu-discs");
        let external = prefix.join("user/disc");
        fs::create_dir_all(&external).unwrap();
        fs::create_dir(&cache).unwrap();
        symlink(&external, cache.join("redirect")).unwrap();
        for target in [
            external,
            PathBuf::from("../.umeshu-discs-other/disc"),
            PathBuf::from("../.umeshu-discs/missing/../../user/disc"),
            cache.join("redirect"),
            cache.join("redirect/missing"),
            cache.join("redirect/../other"),
            cache.clone(),
        ] {
            symlink(&target, &drive).unwrap();
            assert!(!unmount_managed_iso(prefix).unwrap(), "{target:?}");
            assert_eq!(fs::read_link(&drive).unwrap(), target);
            fs::remove_file(&drive).unwrap();
        }
        fs::rename(&cache, prefix.join("old-cache")).unwrap();
        symlink("user", &cache).unwrap();
        symlink("../.umeshu-discs/disc", &drive).unwrap();
        assert!(!unmount_managed_iso(prefix).unwrap());
        assert!(drive.is_symlink());
    }

    #[test]
    fn extracts_cooked_and_raw_media_reuses_cache_and_updates_cdrom_drive() {
        let tmp = Temp::new();
        let prefix = tmp.0.join("prefix");
        let source = tmp.0.join("Disc.ISO");
        for joliet in [false, true] {
            let name = if joliet { "台灣.txt" } else { "MEDIA.TXT" };
            let cooked = image(joliet, &format!("{name};1"));
            for offset in [0, 16, 24] {
                let data = if offset == 0 {
                    cooked.clone()
                } else {
                    let mut raw = Vec::new();
                    for payload in cooked.chunks_exact(BLOCK) {
                        let mut sector = vec![0; 2352];
                        sector[1..11].fill(255);
                        sector[15] = if offset == 16 { 1 } else { 2 };
                        sector[offset..offset + BLOCK].copy_from_slice(payload);
                        raw.extend(sector);
                    }
                    raw
                };
                fs::write(&source, &data).unwrap();
                mount_iso(&prefix, &source).unwrap();
                let target = prefix.join("dosdevices/d:/DATA").join(name);
                let meta = target.metadata().unwrap();
                assert!(meta.permissions().readonly());
                assert!(
                    target
                        .parent()
                        .unwrap()
                        .metadata()
                        .unwrap()
                        .permissions()
                        .readonly()
                );
                assert_eq!(
                    fs::read(&target).unwrap(),
                    &cooked[22 * BLOCK..23 * BLOCK + 1]
                );
                assert_eq!(fs::read(&source).unwrap(), data);
                mount_iso(&prefix, &source).unwrap();
                assert_eq!(target.metadata().unwrap().ino(), meta.ino());
                assert!(
                    fs::read_to_string(prefix.join("system.reg"))
                        .unwrap()
                        .contains("\"d:\"=\"cdrom\"")
                );
            }
        }
    }

    #[test]
    fn joins_multi_extent_files_and_skips_interleaved_gaps() {
        let tmp = Temp::new();
        let source = tmp.0.join("multi.iso");
        let prefix = tmp.0.join("prefix");
        let mut img = image(false, "LARGE.BIN;1");
        img.resize(26 * BLOCK, 0);
        let mut first = record(22, 2 * BLOCK as u32, b"LARGE.BIN;1", false);
        first[25] = 0x80;
        first[26] = 1;
        first[27] = 1;
        let last = record(25, 1, b"LARGE.BIN;1", false);
        let records = [first, last].concat();
        img[21 * BLOCK..21 * BLOCK + records.len()].copy_from_slice(&records);
        img[24 * BLOCK..25 * BLOCK].fill(b'b');
        img[25 * BLOCK] = b'c';
        fs::write(&source, img).unwrap();
        mount_iso(&prefix, &source).unwrap();
        let actual = fs::read(prefix.join("dosdevices/d:/DATA/LARGE.BIN")).unwrap();
        assert_eq!(
            actual,
            [vec![b'a'; BLOCK], vec![b'b'; BLOCK], vec![b'c']].concat()
        );
    }

    #[test]
    fn rejects_invalid_media_and_keeps_last_complete_mount() {
        let tmp = Temp::new();
        let prefix = tmp.0.join("prefix");
        let source = tmp.0.join("Disc.iso");
        let valid = image(false, "GAME.BIN;1");
        fs::write(&source, &valid).unwrap();
        mount_iso(&prefix, &source).unwrap();
        let active = prefix.join("dosdevices/d:");
        let old_mount = fs::read_link(&active).unwrap();
        let mut cycle = valid.clone();
        cycle[19 * BLOCK + 2..19 * BLOCK + 6].copy_from_slice(&19u32.to_le_bytes());
        let mut outside = valid.clone();
        outside[21 * BLOCK + 2..21 * BLOCK + 6].copy_from_slice(&12345u32.to_le_bytes());
        for malformed in [
            image(false, "../bad"),
            image(true, ".."),
            image(false, "A\\B"),
            cycle,
            outside,
            valid[..17 * BLOCK].to_vec(),
        ] {
            fs::write(&source, malformed).unwrap();
            assert!(mount_iso(&prefix, &source).is_err());
            assert_eq!(fs::read_link(&active).unwrap(), old_mount);
            assert!(active.join("DATA/GAME.BIN").is_file());
            assert!(!prefix.join(".umeshu-discs/.extracting").exists());
        }
        let other = tmp.0.join("other");
        fs::create_dir(&other).unwrap();
        symlink(&tmp.0, other.join(".umeshu-discs")).unwrap();
        assert!(mount_iso(&other, &source).is_err());
        assert!(!tmp.0.join(".extracting").exists());
    }
}
