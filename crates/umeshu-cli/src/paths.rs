//! Filesystem boundaries and atomic replacement for executor-owned files.
use crate::Result;
use std::os::unix::fs::{MetadataExt, OpenOptionsExt, symlink};
use std::{
    fs::{self, File},
    io::{self, BufRead, BufReader, Write},
    path::{Component, Path, PathBuf},
    sync::atomic::{AtomicU64, Ordering},
};

// Canonicalize existing ancestors, including aliases such as macOS /tmp.
// A dangling symlink is an error, never a candidate directory to create.
pub(crate) fn location(path: &Path) -> Result<PathBuf> {
    let path = std::path::absolute(path)?;
    match fs::symlink_metadata(&path) {
        Ok(_) => Ok(path.canonicalize()?),
        Err(e) if e.kind() == io::ErrorKind::NotFound => {
            let name = path.file_name().ok_or("invalid directory")?;
            Ok(location(path.parent().ok_or("missing parent")?)?.join(name))
        }
        Err(e) => Err(e.into()),
    }
}

fn relative(value: &str) -> Result<()> {
    if value.is_empty()
        || value.contains(['\\', '\0'])
        || value.as_bytes().get(1) == Some(&b':')
        || value.split('/').any(|p| p.is_empty() || p == "..")
        || !Path::new(value)
            .components()
            .any(|p| matches!(p, Component::Normal(_)))
    {
        return Err(format!("invalid relative path: {value}").into());
    }
    Ok(())
}

/// Resolve a readable relative path, including symlinks that remain inside the root.
pub fn resolve_inside_dir(dir: &Path, value: &str) -> Result<PathBuf> {
    relative(value)?;
    let dir = location(dir)?;
    let resolved = location(&dir.join(value))?;
    if resolved == dir || !resolved.starts_with(&dir) {
        return Err(format!("path escapes {}: {value}", dir.display()).into());
    }
    Ok(resolved)
}

pub(crate) fn reject_link(path: &Path) -> Result<()> {
    match fs::symlink_metadata(path) {
        Ok(m) if m.is_symlink() => Err(format!("unexpected symlink: {}", path.display()).into()),
        Err(e) if e.kind() != io::ErrorKind::NotFound => Err(e.into()),
        _ => Ok(()),
    }
}

/// Resolve an atomic replacement target. Directory symlinks may not redirect writes.
/// The final component is left unresolved so rename replaces the link itself.
pub fn resolve_target_in_prefix(prefix: &Path, value: &str) -> Result<PathBuf> {
    relative(value)?;
    reject_link(prefix)?;
    let mut path = location(prefix)?;
    let mut parts = Path::new(value)
        .components()
        .filter_map(|c| match c {
            Component::Normal(s) => s.to_str(),
            _ => None,
        })
        .peekable();
    let font_path = value
        .to_ascii_lowercase()
        .starts_with("drive_c/windows/fonts/");
    let mut index = 0;
    while let Some(part) = parts.next() {
        if font_path && index < 2 {
            path.push(["drive_c", "windows"][index]);
        } else if font_path && index == 2 {
            let name = match fs::read_dir(&path) {
                Ok(entries) => entries
                    .filter_map(|e| e.ok())
                    .map(|e| e.file_name())
                    .find(|s| s.eq_ignore_ascii_case("Fonts")),
                Err(e) if e.kind() == io::ErrorKind::NotFound => None,
                Err(e) => return Err(e.into()),
            };
            path.push(name.unwrap_or_else(|| "Fonts".into()));
        } else {
            path.push(part);
        }
        if parts.peek().is_some() {
            reject_link(&path)?;
        }
        index += 1;
    }
    Ok(path)
}

static SEQUENCE: AtomicU64 = AtomicU64::new(0);
fn replace(
    target: &Path,
    source_link: Option<&Path>,
    write: impl FnOnce(&mut File) -> io::Result<()>,
) -> Result<()> {
    let parent = target.parent().ok_or("missing target parent")?;
    fs::create_dir_all(parent)?;
    loop {
        let temp = parent.join(format!(
            ".umeshu-tmp-{}-{}",
            std::process::id(),
            SEQUENCE.fetch_add(1, Ordering::Relaxed)
        ));
        let file = if let Some(src) = source_link {
            symlink(src, &temp).map(|()| None)
        } else {
            File::options()
                .write(true)
                .create_new(true)
                .mode(0o600)
                .open(&temp)
                .map(Some)
        };
        let mut file = match file {
            Err(e) if e.kind() == io::ErrorKind::AlreadyExists => continue,
            other => other?,
        };
        let result = file
            .as_mut()
            .map_or(Ok(()), write)
            .and_then(|()| fs::rename(&temp, target));
        if result.is_err() {
            let _ = fs::remove_file(temp);
        }
        return Ok(result?);
    }
}

pub(crate) fn write_atomic(target: &Path, contents: &[u8]) -> Result<()> {
    replace(target, None, |f| f.write_all(contents))
}

// Identical regular files are common after wineboot or a repeated launch.
fn identical(source: &Path, target: &Path) -> io::Result<bool> {
    let existing = match fs::symlink_metadata(target) {
        Ok(m) => m,
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(false),
        Err(e) => return Err(e),
    };
    if !existing.is_file() || existing.nlink() != 1 || existing.len() != fs::metadata(source)?.len()
    {
        return Ok(false);
    }
    let mut a = BufReader::new(File::open(source)?);
    let mut b = BufReader::new(File::open(target)?);
    loop {
        let left = a.fill_buf()?;
        let right = b.fill_buf()?;
        let n = left.len().min(right.len());
        if n == 0 {
            return Ok(left.len() == right.len());
        }
        if left[..n] != right[..n] {
            return Ok(false);
        }
        a.consume(n);
        b.consume(n);
    }
}

pub(crate) fn stage_atomic(src: &Path, target: &Path, link: bool) -> Result<()> {
    if link
        && (fs::read_link(target).ok().as_deref() == Some(src)
            || replace(target, Some(src), |_| Ok(())).is_ok())
    {
        return Ok(());
    }
    if identical(src, target)? {
        return Ok(());
    }
    replace(target, None, |f| {
        io::copy(&mut File::open(src)?, f).map(|_| ())
    })
}
