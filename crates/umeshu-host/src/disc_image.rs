//! Read-only ISO9660 and Joliet CD-ROMs for a locked desktop Wine prefix.

use crate::paths::{
    delete_tree, ensure_symlink, location, reject_link, resolve_target_in_prefix, write_atomic,
};
use crate::wine_registry;
use std::collections::HashSet;
use std::fs::{self, File, Metadata, Permissions};
use std::io::{self, BufReader, BufWriter, Read, Seek, SeekFrom, Write};
use std::os::unix::fs::{FileExt, MetadataExt, OpenOptionsExt, PermissionsExt, symlink};
use std::path::{Component, Path, PathBuf};
use umeshu_launch::{RegistryEntry, RegistryValue};

const BLOCK: usize = 2048;
const BUFFER_SIZE: usize = 128 * 1024;
const DISC_CACHE: &str = ".umeshu-discs";
const DRIVES: &str = r"HKEY_LOCAL_MACHINE\Software\Wine\Drives";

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
            file: BufReader::with_capacity(BUFFER_SIZE, file),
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

    fn copy_extent(&mut self, extent: Extent, out: &mut impl Write) -> io::Result<()> {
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
        let mut continued: Option<(String, BufWriter<File>)> = None;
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
                    BufWriter::with_capacity(BUFFER_SIZE, File::create_new(child)?)
                };
                self.charge(image, extent)?;
                image.copy_extent(extent, &mut out)?;
                if more {
                    continued = Some((name, out));
                } else {
                    out.into_inner()
                        .map_err(|e| e.into_error())?
                        .set_permissions(Permissions::from_mode(0o444))?;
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

// FIPS 180-4, sections 5 and 6.2. Both callers know the exact input length,
// so only the last read needs padding, even when the image spans many buffers.
fn sha256(mut reader: impl Read, size: u64) -> io::Result<String> {
    let mut state = [
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab,
        0x5be0cd19,
    ];
    let mut buf = vec![0; BUFFER_SIZE + 64];
    let mut left = size;
    loop {
        let mut n = left.min(BUFFER_SIZE as u64) as usize;
        reader.read_exact(&mut buf[..n])?;
        left -= n as u64;
        if left == 0 {
            let end = (n + 9).next_multiple_of(64);
            buf[n] = 0x80;
            buf[n + 1..end - 8].fill(0);
            buf[end - 8..end].copy_from_slice(&size.wrapping_mul(8).to_be_bytes());
            n = end;
        }
        for block in buf[..n].chunks_exact(64) {
            sha256_block(&mut state, block);
        }
        if left == 0 {
            break;
        }
    }
    use std::fmt::Write as _;
    let mut hex = String::with_capacity(64);
    for word in state {
        write!(hex, "{word:08x}").unwrap();
    }
    Ok(hex)
}

fn sha256_block(state: &mut [u32; 8], block: &[u8]) {
    const K: [u32; 64] = [
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
        0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
        0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
        0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
        0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
        0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
        0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
        0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
        0xc67178f2,
    ];
    let mut w = [0u32; 64];
    for (word, bytes) in w.iter_mut().zip(block.chunks_exact(4)) {
        *word = u32::from_be_bytes(bytes.try_into().unwrap());
    }
    for i in 16..64 {
        let x = w[i - 15];
        let y = w[i - 2];
        let s0 = x.rotate_right(7) ^ x.rotate_right(18) ^ (x >> 3);
        let s1 = y.rotate_right(17) ^ y.rotate_right(19) ^ (y >> 10);
        w[i] = w[i - 16]
            .wrapping_add(s0)
            .wrapping_add(w[i - 7])
            .wrapping_add(s1);
    }
    let [mut a, mut b, mut c, mut d, mut e, mut f, mut g, mut h] = *state;
    for (k, word) in K.into_iter().zip(w) {
        let sum1 = e.rotate_right(6) ^ e.rotate_right(11) ^ e.rotate_right(25);
        let choose = (e & f) ^ (!e & g);
        let t1 = h
            .wrapping_add(sum1)
            .wrapping_add(choose)
            .wrapping_add(k)
            .wrapping_add(word);
        let sum0 = a.rotate_right(2) ^ a.rotate_right(13) ^ a.rotate_right(22);
        let majority = (a & b) ^ (a & c) ^ (b & c);
        let t2 = sum0.wrapping_add(majority);
        [a, b, c, d, e, f, g, h] = [t1.wrapping_add(t2), a, b, c, d.wrapping_add(t1), e, f, g];
    }
    for (word, value) in state.iter_mut().zip([a, b, c, d, e, f, g, h]) {
        *word = word.wrapping_add(value);
    }
}

fn fingerprint(file: &mut File, size: u64) -> io::Result<String> {
    file.rewind()?;
    let digest = sha256(file, size)?;
    Ok(format!("iso-v2-{size:x}-{}", &digest[..32]))
}

fn sample_hash(file: &File, size: u64) -> io::Result<String> {
    const SAMPLE: u64 = 64 * 1024;
    let mut head = vec![0; size.min(SAMPLE) as usize];
    file.read_exact_at(&mut head, 0)?;
    if size <= SAMPLE {
        return sha256(head.as_slice(), size);
    }
    let mut tail = vec![0; SAMPLE as usize];
    file.read_exact_at(&mut tail, size - SAMPLE)?;
    sha256(head.as_slice().chain(tail.as_slice()), 2 * SAMPLE)
}

#[derive(PartialEq, Eq, serde::Serialize, serde::Deserialize)]
struct FileStamp {
    dev: u64,
    ino: u64,
    size: u64,
    mtime: i64,
    mtime_nsec: i64,
    ctime: i64,
    ctime_nsec: i64,
}

impl From<Metadata> for FileStamp {
    fn from(meta: Metadata) -> Self {
        Self {
            dev: meta.dev(),
            ino: meta.ino(),
            size: meta.len(),
            mtime: meta.mtime(),
            mtime_nsec: meta.mtime_nsec(),
            ctime: meta.ctime(),
            ctime_nsec: meta.ctime_nsec(),
        }
    }
}

impl FileStamp {
    fn verify(&self, file: &File) -> io::Result<()> {
        if *self != Self::from(file.metadata()?) {
            return Err(invalid("ISO image changed during preparation"));
        }
        Ok(())
    }
}

#[derive(serde::Serialize, serde::Deserialize)]
struct IndexEntry {
    stamp: FileStamp,
    sample: String,
    key: String,
}

impl IndexEntry {
    fn valid(&self) -> bool {
        let prefix = format!("iso-v2-{:x}-", self.stamp.size);
        let hex = |b| matches!(b, b'0'..=b'9' | b'a'..=b'f');
        self.sample.len() == 64
            && self.sample.bytes().all(hex)
            && self
                .key
                .strip_prefix(&prefix)
                .is_some_and(|digest| digest.len() == 32 && digest.bytes().all(hex))
    }
}

const INDEX_LIMIT: usize = 64;

fn read_index(path: &Path) -> io::Result<Vec<IndexEntry>> {
    reject_link(path)?;
    match fs::symlink_metadata(path) {
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(Vec::new()),
        Err(err) => return Err(err),
        Ok(meta) if !meta.is_file() => return Err(invalid("expected regular ISO cache index")),
        Ok(_) => {}
    }
    // An oversized or corrupt index is a cache miss. Bound reads even for
    // prefixes imported from another machine.
    let mut bytes = Vec::new();
    File::options()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW)
        .open(path)?
        .take(32 * 1024)
        .read_to_end(&mut bytes)?;
    let mut entries: Vec<IndexEntry> = serde_json::from_slice(&bytes).unwrap_or_default();
    entries.truncate(INDEX_LIMIT);
    entries.retain(IndexEntry::valid);
    Ok(entries)
}

struct CacheEntry {
    cache: PathBuf,
    marker: PathBuf,
}

impl CacheEntry {
    fn new(root: &Path, key: &str) -> io::Result<Self> {
        let cache = root.join(key);
        let marker = root.join(format!("{key}.ready"));
        reject_link(&cache)?;
        reject_link(&marker)?;
        Ok(Self { cache, marker })
    }

    fn complete(&self) -> bool {
        self.cache.is_dir() && self.marker.is_file()
    }

    fn extract(&self, file: &File, before: &FileStamp) -> io::Result<()> {
        // Clear an orphan marker before publishing another directory at this key.
        delete_tree(&self.marker)?;
        delete_tree(&self.cache)?;
        let (mut image, root, joliet) = Image::probe(file.try_clone()?)?;
        let staging = self.cache.with_file_name(".extracting");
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
            before.verify(file)?;
            self.publish(&staging)
        })();
        if result.is_err() {
            delete_tree(&staging)?;
        }
        result
    }

    fn publish(&self, staging: &Path) -> io::Result<()> {
        fs::rename(staging, &self.cache)?;
        // macOS 15 rejects renaming a 0o555 directory. Publish the sibling
        // marker only once the final permissions are in effect.
        let result = fs::set_permissions(&self.cache, Permissions::from_mode(0o555))
            .and_then(|()| write_atomic(&self.marker, b"1\n"));
        if result.is_err() {
            let marker_cleanup = delete_tree(&self.marker);
            delete_tree(&self.cache)?;
            marker_cleanup?;
        }
        result
    }
}

fn prepare_cache(root: &Path, file: &mut File, before: FileStamp) -> io::Result<String> {
    let index = root.join(".index");
    let sample = sample_hash(file, before.size)?;
    let mut entries = read_index(&index)?;
    if let Some(entry) = entries
        .iter()
        .find(|e| e.stamp == before && e.sample == sample)
        && CacheEntry::new(root, &entry.key)?.complete()
    {
        before.verify(file)?;
        return Ok(entry.key.clone());
    }

    let key = fingerprint(file, before.size)?;
    before.verify(file)?;
    let entry = CacheEntry::new(root, &key)?;
    if !entry.complete() {
        entry.extract(file, &before)?;
    }
    entries.retain(|e| (e.stamp.dev, e.stamp.ino) != (before.dev, before.ino));
    entries.insert(
        0,
        IndexEntry {
            stamp: before,
            sample,
            key: key.clone(),
        },
    );
    entries.truncate(INDEX_LIMIT);
    write_atomic(&index, &serde_json::to_vec(&entries)?)?;
    Ok(key)
}

#[derive(PartialEq, Eq)]
enum DriveState {
    Missing,
    ManagedSymlink(PathBuf),
    Unmanaged,
}

fn classify_drive(drive: &Path, cache: &Path) -> io::Result<DriveState> {
    use DriveState::*;
    match fs::symlink_metadata(drive) {
        Ok(meta) if !meta.is_symlink() => return Ok(Unmanaged),
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(Missing),
        Err(err) => return Err(err),
        Ok(_) => {}
    }
    if cache.is_symlink() {
        return Ok(Unmanaged);
    }
    // Resolve existing ancestors before applying ".." so a link cannot disguise
    // an escape. location also handles missing components of evicted images.
    let original = fs::read_link(drive)?;
    let mut target = drive.parent().unwrap().to_owned();
    for component in original.components() {
        if component == Component::ParentDir {
            let Ok(resolved) = location(&target) else {
                return Ok(Unmanaged);
            };
            target = resolved;
            target.pop();
        } else {
            target.push(component);
        }
    }
    let Ok(target) = location(&target) else {
        return Ok(Unmanaged);
    };
    if target == cache || !target.starts_with(cache) {
        return Ok(Unmanaged);
    }
    Ok(ManagedSymlink(original))
}

// The caller holds the prefix lock. Change the link first and perform exactly
// one atomic hive replacement last, restoring the original link on failure.
fn update_drive(
    prefix: &Path,
    drive: &Path,
    old: Option<&Path>,
    target: Option<&Path>,
) -> io::Result<()> {
    if old != target {
        match (old, target) {
            (None, Some(path)) => {
                fs::create_dir_all(drive.parent().unwrap())?;
                symlink(path, drive)?;
            }
            (Some(_), Some(path)) => ensure_symlink(path, drive)?,
            (_, None) => fs::remove_file(drive)?,
        }
    }
    let result = if target.is_some() {
        wine_registry::apply_entries(
            prefix,
            &[RegistryEntry {
                path: DRIVES.into(),
                name: "d:".into(),
                value: RegistryValue::String("cdrom".into()),
            }],
        )
    } else {
        wine_registry::delete_values(prefix, &[(DRIVES, "d:")])
    };
    if let Err(err) = &result
        && old != target
    {
        let rollback = match old {
            Some(path) => ensure_symlink(path, drive),
            None => fs::remove_file(drive),
        };
        if let Err(restore) = rollback {
            return Err(io::Error::other(format!(
                "Wine registry update failed ({err}), restoring drive D: failed ({restore})"
            )));
        }
    }
    result
}

/// Remove a managed D: link and its Wine drive value, retaining extracted images.
/// Returns true if the link was removed. The caller must hold the prefix lock
/// and ensure its wineserver has exited.
pub fn unmount_managed_iso(prefix: &Path) -> io::Result<bool> {
    let drive = resolve_target_in_prefix(prefix, "dosdevices/d:")?;
    let root = resolve_target_in_prefix(prefix, DISC_CACHE)?;
    let DriveState::ManagedSymlink(previous) = classify_drive(&drive, &root)? else {
        return Ok(false);
    };
    wine_registry::hive_exists(&prefix.join("system.reg"))?;
    update_drive(prefix, &drive, Some(&previous), None)?;
    Ok(true)
}

/// Mount an image from `.umeshu-discs` and register Wine drive D as a CD-ROM.
/// The caller must hold the prefix lock and ensure its wineserver has exited.
pub fn mount_iso(prefix: &Path, source: &Path) -> io::Result<()> {
    let drive = resolve_target_in_prefix(prefix, "dosdevices/d:")?;
    let root = resolve_target_in_prefix(prefix, DISC_CACHE)?;
    let previous = classify_drive(&drive, &root)?;
    let old = match &previous {
        DriveState::Missing => None,
        DriveState::ManagedSymlink(path) => Some(path.as_path()),
        DriveState::Unmanaged => {
            return Err(io::Error::new(
                io::ErrorKind::AlreadyExists,
                "Wine drive D: is not managed by Umeshu",
            ));
        }
    };
    reject_link(&root)?;
    wine_registry::hive_exists(&prefix.join("system.reg"))?;
    let mut file = File::open(source)?;
    let before = file.metadata()?;
    if !before.is_file() {
        return Err(invalid("ISO source must be a regular file"));
    }
    let key = prepare_cache(&root, &mut file, before.into())?;
    let target = Path::new("..").join(DISC_CACHE).join(key);
    if classify_drive(&drive, &root)? != previous {
        return Err(invalid("Wine drive D: changed during ISO preparation"));
    }
    update_drive(prefix, &drive, old, Some(&target))
}

#[cfg(test)]
mod tests {
    use super::*;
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
    fn sha256_vectors_and_deterministic_cache_key() {
        assert_eq!(
            sha256(&b"abc"[..], 3).unwrap(),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
        );
        let padded = b"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
        assert_eq!(
            sha256(padded.as_slice(), 56).unwrap(),
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"
        );
        assert_eq!(
            sha256(io::repeat(b'a'), 1_000_000).unwrap(),
            "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"
        );
        let tmp = Temp::new();
        let source = tmp.0.join("source");
        fs::write(&source, b"abc").unwrap();
        let mut file = File::open(source).unwrap();
        for _ in 0..2 {
            assert_eq!(
                fingerprint(&mut file, 3).unwrap(),
                "iso-v2-3-ba7816bf8f01cfea414140de5dae2223"
            );
        }
    }

    #[test]
    fn indexed_hit_skips_full_read_and_in_place_edits_invalidate_it() {
        let tmp = Temp::new();
        let prefix = &tmp.0;
        let root = prefix.join(DISC_CACHE);
        let source = prefix.join("disc.iso");
        let mut img = image(false, "DATA.BIN");
        img.resize(192 * 1024, 0);
        fs::write(&source, img).unwrap();
        mount_iso(prefix, &source).unwrap();
        let drive = prefix.join("dosdevices/d:");
        let cache = drive.canonicalize().unwrap();
        let index = root.join(".index");
        let inode = index.metadata().unwrap().ino();
        let mut file = File::options()
            .read(true)
            .write(true)
            .open(&source)
            .unwrap();
        let before = FileStamp::from(file.metadata().unwrap());
        let key = prepare_cache(&root, &mut file, before).unwrap();
        // Sample reads use pread. A full hash would have advanced the cursor.
        assert_eq!(file.stream_position().unwrap(), 0);
        assert_eq!(root.join(&key).canonicalize().unwrap(), cache);
        assert_eq!(index.metadata().unwrap().ino(), inode);

        // Even if a middle edit leaves both samples intact, a changed stamp
        // must be caught on the hit and the full-hash branches.
        let before = FileStamp::from(file.metadata().unwrap());
        file.write_all_at(b"x", 96 * 1024).unwrap();
        file.set_modified(std::time::UNIX_EPOCH).unwrap();
        assert!(prepare_cache(&root, &mut file, before).is_err());
        assert_eq!(file.stream_position().unwrap(), 0);
        let old_stamp = read_index(&index).unwrap().remove(0).stamp;
        file.write_all_at(b"y", 192 * 1024 - 1).unwrap();
        assert!(prepare_cache(&root, &mut file, old_stamp).is_err());
        assert_eq!(file.stream_position().unwrap(), 192 * 1024);

        file.write_all_at(b"z", 22 * BLOCK as u64).unwrap();
        mount_iso(prefix, &source).unwrap();
        assert_ne!(drive.canonicalize().unwrap(), cache);
        assert_eq!(fs::read(drive.join("DATA/DATA.BIN")).unwrap()[0], b'z');
        assert_eq!(fs::read(cache.join("DATA/DATA.BIN")).unwrap()[0], b'a');
        assert_eq!(read_index(&index).unwrap().len(), 1);
    }

    #[test]
    fn invalid_index_keys_and_cache_symlinks_cannot_redirect_mounts() {
        let tmp = Temp::new();
        let prefix = &tmp.0;
        let root = prefix.join(DISC_CACHE);
        let source = prefix.join("disc.iso");
        fs::write(&source, image(false, "DATA.BIN")).unwrap();
        mount_iso(prefix, &source).unwrap();
        let index = root.join(".index");
        let mut entries = read_index(&index).unwrap();
        let cache = root.join(&entries[0].key);
        entries[0].key = "../other".into();
        fs::create_dir(prefix.join("other")).unwrap();
        fs::write(prefix.join("other.ready"), b"1\n").unwrap();
        fs::write(&index, serde_json::to_vec(&entries).unwrap()).unwrap();
        mount_iso(prefix, &source).unwrap();
        let drive = prefix.join("dosdevices/d:");
        assert_eq!(drive.canonicalize().unwrap(), cache.canonicalize().unwrap());
        assert!(unmount_managed_iso(prefix).unwrap());
        for path in [index, cache.with_extension("ready"), cache] {
            let saved = root.join("saved");
            if path.is_dir() {
                fs::set_permissions(&path, Permissions::from_mode(0o755)).unwrap();
            }
            fs::rename(&path, &saved).unwrap();
            symlink(&saved, &path).unwrap();
            assert!(mount_iso(prefix, &source).is_err());
            assert!(!drive.is_symlink());
            fs::remove_file(&path).unwrap();
            fs::rename(saved, path).unwrap();
        }
    }

    #[test]
    fn hive_failure_restores_previous_drive_or_absence() {
        let tmp = Temp::new();
        let prefix = &tmp.0;
        let source = prefix.join("disc.iso");
        fs::write(&source, image(false, "DATA.BIN")).unwrap();
        let hive = prefix.join("system.reg");
        let drive = prefix.join("dosdevices/d:");
        symlink(&source, &hive).unwrap();
        assert!(mount_iso(prefix, &source).is_err());
        assert!(!prefix.join(DISC_CACHE).exists());
        fs::remove_file(&hive).unwrap();
        fs::write(&hive, [0xff]).unwrap();
        assert!(mount_iso(prefix, &source).is_err());
        assert!(!drive.is_symlink());
        let old = Path::new("../.umeshu-discs/previous");
        symlink(old, &drive).unwrap();
        assert!(mount_iso(prefix, &source).is_err());
        assert_eq!(fs::read_link(&drive).unwrap(), old);
        assert!(unmount_managed_iso(prefix).is_err());
        assert_eq!(fs::read_link(&drive).unwrap(), old);
        assert_eq!(fs::read(&hive).unwrap(), [0xff]);
        fs::remove_file(&hive).unwrap();
        symlink(&source, &hive).unwrap();
        assert!(unmount_managed_iso(prefix).is_err());
        assert_eq!(fs::read_link(&drive).unwrap(), old);
        assert_eq!(fs::read_link(&hive).unwrap(), source);
    }

    #[test]
    fn mount_preserves_unmanaged_drive_and_hive_before_caching() {
        let tmp = Temp::new();
        let prefix = &tmp.0;
        let source = prefix.join("disc.iso");
        fs::write(&source, image(false, "DATA.BIN")).unwrap();
        let drive = prefix.join("dosdevices/d:");
        fs::create_dir(prefix.join("dosdevices")).unwrap();
        let hive = prefix.join("system.reg");
        fs::write(&hive, b"keep\n").unwrap();
        let original = hive.metadata().unwrap().ino();
        let check = || {
            let inode = fs::symlink_metadata(&drive).unwrap().ino();
            assert_eq!(
                mount_iso(prefix, &source).unwrap_err().kind(),
                io::ErrorKind::AlreadyExists
            );
            assert_eq!(fs::symlink_metadata(&drive).unwrap().ino(), inode);
            assert_eq!(hive.metadata().unwrap().ino(), original);
            assert_eq!(fs::read(&hive).unwrap(), b"keep\n");
            assert!(!prefix.join(DISC_CACHE).exists());
        };
        symlink("../disc.iso", &drive).unwrap();
        check();
        assert_eq!(fs::read_link(&drive).unwrap(), Path::new("../disc.iso"));
        fs::remove_file(&drive).unwrap();
        fs::write(&drive, b"private").unwrap();
        check();
        assert_eq!(fs::read(&drive).unwrap(), b"private");
        fs::remove_file(&drive).unwrap();
        fs::create_dir(&drive).unwrap();
        check();
        assert!(drive.is_dir());
        fs::remove_dir(&drive).unwrap();
        symlink("../.umeshu-discs/disc", &drive).unwrap();
        symlink("missing", prefix.join(DISC_CACHE)).unwrap();
        check();
        assert!(prefix.join(DISC_CACHE).is_symlink());
    }

    #[test]
    fn unmount_removes_only_managed_cdrom_value() {
        let tmp = Temp::new();
        let prefix = &tmp.0;
        let source = prefix.join("disc.iso");
        fs::write(&source, image(false, "DATA.BIN")).unwrap();
        let hive = prefix.join("system.reg");
        let original = "[Software\\\\Wine\\\\Drives] 123\n\"e:\"=\"network\"\n";
        fs::write(&hive, original).unwrap();
        mount_iso(prefix, &source).unwrap();
        assert!(
            fs::read_to_string(&hive)
                .unwrap()
                .contains("\"d:\"=\"cdrom\"")
        );
        assert!(unmount_managed_iso(prefix).unwrap());
        assert_eq!(fs::read_to_string(&hive).unwrap(), original);
    }

    #[test]
    fn failed_marker_publication_removes_renamed_tree() {
        let tmp = Temp::new();
        let staged = tmp.0.join(".extracting");
        fs::create_dir(&staged).unwrap();
        fs::write(staged.join("item"), b"contents").unwrap();
        let entry = CacheEntry::new(&tmp.0, "disc").unwrap();
        // A directory at the marker path forces the atomic file rename to fail.
        fs::create_dir(&entry.marker).unwrap();
        assert!(entry.publish(&staged).is_err());
        assert!(!staged.exists());
        assert!(!entry.cache.exists());
        assert!(!entry.marker.exists());
    }

    #[test]
    fn missing_marker_rebuilds_readonly_cache_and_orphan_marker() {
        let tmp = Temp::new();
        let prefix = &tmp.0;
        let source = prefix.join("disc.iso");
        fs::write(&source, image(false, "DATA.BIN")).unwrap();
        mount_iso(prefix, &source).unwrap();
        let cache = prefix.join("dosdevices/d:").canonicalize().unwrap();
        let marker = cache.with_extension("ready");
        assert_eq!(fs::read(&marker).unwrap(), b"1\n");
        assert_eq!(fs::read_dir(&cache).unwrap().count(), 1);
        fs::remove_file(&marker).unwrap();
        fs::set_permissions(&cache, Permissions::from_mode(0o755)).unwrap();
        fs::write(cache.join("stale"), b"incomplete").unwrap();
        mount_iso(prefix, &source).unwrap();
        assert!(!cache.join("stale").exists());
        assert!(cache.metadata().unwrap().permissions().readonly());
        delete_tree(&cache).unwrap();
        fs::write(&marker, b"orphan").unwrap();
        mount_iso(prefix, &source).unwrap();
        assert!(cache.join("DATA/DATA.BIN").is_file());
        assert_eq!(fs::read(marker).unwrap(), b"1\n");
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

    fn raw_image(cooked: &[u8], offset: usize) -> Vec<u8> {
        let mut raw = Vec::new();
        for payload in cooked.chunks_exact(BLOCK) {
            let mut sector = [0; 2352];
            sector[1..11].fill(255);
            sector[15] = if offset == 16 { 1 } else { 2 };
            sector[offset..offset + BLOCK].copy_from_slice(payload);
            raw.extend(sector);
        }
        raw
    }

    #[test]
    fn extracts_cooked_and_raw_media_reuses_cache_and_updates_cdrom_drive() {
        let tmp = Temp::new();
        let prefix = tmp.0.join("prefix");
        let source = tmp.0.join("Disc.ISO");
        for joliet in [false, true] {
            let name = if joliet { "台灣.txt" } else { "MEDIA.TXT" };
            let cooked = image(joliet, &format!("{name};1"));
            for data in [
                cooked.clone(),
                raw_image(&cooked, 16),
                raw_image(&cooked, 24),
            ] {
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
        for data in [raw_image(&img, 16), raw_image(&img, 24), img] {
            fs::write(&source, data).unwrap();
            mount_iso(&prefix, &source).unwrap();
            let output = prefix.join("dosdevices/d:/DATA/LARGE.BIN");
            assert!(output.metadata().unwrap().permissions().readonly());
            assert_eq!(
                fs::read(output).unwrap(),
                [vec![b'a'; BLOCK], vec![b'b'; BLOCK], vec![b'c']].concat()
            );
        }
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
