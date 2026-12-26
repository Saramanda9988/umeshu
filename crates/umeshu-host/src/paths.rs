//! Filesystem boundary checks, atomic replacement, and symlink-safe tree helpers.
//!
//! All functions return [`io::Result`] so both desktop CLI tooling (`umeshu-cli`)
//! and the Android/host FFI layer (`umeshu-host`) share the exact same boundary
//! guarantees without duplicating POSIX filesystem logic.

use std::fs::{self, File};
use std::io::{self, BufRead, BufReader, Write};
use std::os::unix::fs::{MetadataExt, OpenOptionsExt, PermissionsExt, symlink};
use std::path::{Component, Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};

static TEMP_SEQUENCE: AtomicU64 = AtomicU64::new(0);

/// Canonicalize existing ancestors of `path`, including platform aliases such as
/// macOS `/tmp` -> `/private/tmp`.
///
/// Missing trailing components are appended lexically onto the deepest existing
/// canonical ancestor. A dangling symlink at any existing path is an error rather
/// than a candidate directory to create.
pub fn location(path: &Path) -> io::Result<PathBuf> {
    let path = std::path::absolute(path)?;
    match fs::symlink_metadata(&path) {
        Ok(_) => path.canonicalize(),
        Err(err) if err.kind() == io::ErrorKind::NotFound => {
            let name = path
                .file_name()
                .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "invalid directory"))?;
            let parent = path
                .parent()
                .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "missing parent"))?;
            Ok(location(parent)?.join(name))
        }
        Err(err) => Err(err),
    }
}

/// Reject `path` if it exists as a symbolic link (including a dangling link).
///
/// A missing path is permitted and returns `Ok(())`.
pub fn reject_link(path: &Path) -> io::Result<()> {
    match fs::symlink_metadata(path) {
        Ok(meta) if meta.is_symlink() => Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            format!("unexpected symlink: {}", path.display()),
        )),
        Err(err) if err.kind() != io::ErrorKind::NotFound => Err(err),
        _ => Ok(()),
    }
}

fn validate_relative(value: &str) -> io::Result<()> {
    if value.is_empty()
        || value.contains(['\\', '\0'])
        || value.as_bytes().get(1) == Some(&b':')
        || value.split('/').any(|part| part.is_empty() || part == "..")
        || !Path::new(value)
            .components()
            .any(|component| matches!(component, Component::Normal(_)))
    {
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            format!("invalid relative path: {value}"),
        ));
    }
    Ok(())
}

/// Resolve a readable relative path inside `dir`, allowing symlinks only when
/// their canonical target remains strictly inside `dir`.
pub fn resolve_inside_dir(dir: &Path, value: &str) -> io::Result<PathBuf> {
    validate_relative(value)?;
    let dir = location(dir)?;
    let resolved = location(&dir.join(value))?;
    if resolved == dir || !resolved.starts_with(&dir) {
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            format!("path escapes {}: {value}", dir.display()),
        ));
    }
    Ok(resolved)
}

/// Resolve an atomic replacement target inside `prefix`.
///
/// Rejects path traversal, backslashes, NUL bytes, drive letters, and any
/// symbolic link at `prefix` or any intermediate directory component. The final
/// leaf component is left unresolved so atomic rename replaces a leaf link itself
/// without following it.
///
/// Paths under `drive_c/windows/fonts/` (case-insensitive) reuse an existing
/// `Fonts`/`fonts` directory name when present so case-sensitive filesystems do
/// not create duplicate font directories.
pub fn resolve_target_in_prefix(prefix: &Path, value: &str) -> io::Result<PathBuf> {
    validate_relative(value)?;
    reject_link(prefix)?;
    let mut path = location(prefix)?;
    let mut parts = Path::new(value)
        .components()
        .filter_map(|component| match component {
            Component::Normal(segment) => segment.to_str(),
            _ => None,
        })
        .peekable();
    let font_path = value
        .to_ascii_lowercase()
        .starts_with("drive_c/windows/fonts/");
    let mut index = 0usize;
    while let Some(part) = parts.next() {
        if font_path && index < 2 {
            path.push(["drive_c", "windows"][index]);
        } else if font_path && index == 2 {
            let existing_name = match fs::read_dir(&path) {
                Ok(entries) => entries
                    .filter_map(io::Result::ok)
                    .map(|entry| entry.file_name())
                    .find(|name| name.eq_ignore_ascii_case("Fonts")),
                Err(err) if err.kind() == io::ErrorKind::NotFound => None,
                Err(err) => return Err(err),
            };
            path.push(existing_name.unwrap_or_else(|| "Fonts".into()));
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

#[cfg(any(target_os = "linux", target_os = "android"))]
fn rename_noreplace(temp: &Path, target: &Path) -> io::Result<()> {
    use std::ffi::CString;
    use std::os::unix::ffi::OsStrExt;

    const RENAME_NOREPLACE: libc::c_uint = 1;
    let src = CString::new(temp.as_os_str().as_bytes())
        .map_err(|_| io::Error::new(io::ErrorKind::InvalidInput, "NUL byte in temp path"))?;
    let dst = CString::new(target.as_os_str().as_bytes())
        .map_err(|_| io::Error::new(io::ErrorKind::InvalidInput, "NUL byte in target path"))?;
    // SAFETY: `src` and `dst` are valid NUL-terminated C strings alive for the duration of the syscall.
    let rc = unsafe {
        libc::syscall(
            libc::SYS_renameat2,
            libc::AT_FDCWD,
            src.as_ptr(),
            libc::AT_FDCWD,
            dst.as_ptr(),
            RENAME_NOREPLACE,
        )
    };
    if rc == 0 {
        Ok(())
    } else {
        Err(io::Error::last_os_error())
    }
}

fn publish_if_absent(temp: &Path, target: &Path) -> io::Result<()> {
    // Android SELinux untrusted_app policy forbids link(2) on app_data_file
    // with EACCES; use renameat2(RENAME_NOREPLACE) on Linux/Android instead.
    #[cfg(any(target_os = "linux", target_os = "android"))]
    match rename_noreplace(temp, target) {
        Ok(()) => return Ok(()),
        Err(err) if err.kind() == io::ErrorKind::AlreadyExists => {
            if fs::symlink_metadata(target)?.is_file() {
                return fs::remove_file(temp);
            }
            return Err(err);
        }
        Err(err)
            if matches!(
                err.raw_os_error(),
                Some(libc::ENOSYS | libc::EINVAL | libc::EOPNOTSUPP)
            ) => {}
        Err(err) => return Err(err),
    }

    match fs::hard_link(temp, target) {
        Ok(()) => {}
        Err(err)
            if err.kind() == io::ErrorKind::AlreadyExists
                && fs::symlink_metadata(target)?.is_file() => {}
        Err(err) => return Err(err),
    }
    fs::remove_file(temp)
}

fn replace_atomic(
    target: &Path,
    source_link: Option<&Path>,
    replace: bool,
    write: impl FnOnce(&mut File) -> io::Result<()>,
) -> io::Result<()> {
    let parent = target
        .parent()
        .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "missing target parent"))?;
    if !parent.as_os_str().is_empty() {
        fs::create_dir_all(parent)?;
    }
    loop {
        let temp = parent.join(format!(
            ".umeshu-tmp-{}-{}",
            std::process::id(),
            TEMP_SEQUENCE.fetch_add(1, Ordering::Relaxed)
        ));
        let opened = if let Some(src) = source_link {
            symlink(src, &temp).map(|()| None)
        } else {
            File::options()
                .write(true)
                .create_new(true)
                .mode(0o600)
                .open(&temp)
                .map(Some)
        };
        let mut file = match opened {
            Err(err) if err.kind() == io::ErrorKind::AlreadyExists => continue,
            other => other?,
        };
        let result = file.as_mut().map_or(Ok(()), write).and_then(|()| {
            if replace {
                fs::rename(&temp, target)
            } else {
                publish_if_absent(&temp, target)
            }
        });
        if result.is_err() {
            let _ = fs::remove_file(&temp);
        }
        return result;
    }
}

/// Atomically write `contents` to `target` via a private temporary file in the
/// same parent directory followed by `rename`.
///
/// Creates missing parent directories and replaces any existing file or leaf
/// symlink without following it.
pub fn write_atomic(target: &Path, contents: &[u8]) -> io::Result<()> {
    replace_atomic(target, None, true, |file| file.write_all(contents))
}

/// Publish complete contents only if the destination does not already exist.
pub(crate) fn write_atomic_if_absent(target: &Path, contents: &[u8]) -> io::Result<()> {
    replace_atomic(target, None, false, |file| file.write_all(contents))
}

/// Atomically copy the contents of `src` to `target` via a temporary file in
/// `target`'s parent directory followed by `rename`.
pub fn copy_atomic(src: &Path, target: &Path) -> io::Result<()> {
    replace_atomic(target, None, true, |file| {
        io::copy(&mut File::open(src)?, file).map(|_| ())
    })
}

/// Return whether `target` is already an unshared regular file (`nlink == 1`, not
/// a symlink) with byte-for-byte identical contents to `source`.
pub(crate) fn identical_files(source: &Path, target: &Path) -> io::Result<bool> {
    let existing = match fs::symlink_metadata(target) {
        Ok(meta) => meta,
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(false),
        Err(err) => return Err(err),
    };
    if !existing.is_file() || existing.nlink() != 1 || existing.len() != fs::metadata(source)?.len()
    {
        return Ok(false);
    }
    let mut left_reader = BufReader::new(File::open(source)?);
    let mut right_reader = BufReader::new(File::open(target)?);
    loop {
        let left = left_reader.fill_buf()?;
        let right = right_reader.fill_buf()?;
        let common = left.len().min(right.len());
        if common == 0 {
            return Ok(left.len() == right.len());
        }
        if left[..common] != right[..common] {
            return Ok(false);
        }
        left_reader.consume(common);
        right_reader.consume(common);
    }
}

/// Atomically stage `src` to `target`, preferring a symbolic link when `link` is
/// `true` and falling back to an atomic copy if linking fails.
///
/// When `target` is already a symlink pointing to `src` (with `link == true`) or
/// an identical unshared regular file, no write is performed.
pub fn stage_atomic(src: &Path, target: &Path, link: bool) -> io::Result<()> {
    if link
        && (fs::read_link(target).ok().as_deref() == Some(src)
            || replace_atomic(target, Some(src), true, |_| Ok(())).is_ok())
    {
        return Ok(());
    }
    if identical_files(src, target)? {
        return Ok(());
    }
    copy_atomic(src, target)
}

/// Ensure `link_file` is a symbolic link pointing to `link_target`.
///
/// Replaces an existing file or mismatched symlink atomically without following it.
pub fn ensure_symlink(link_target: &Path, link_file: &Path) -> io::Result<()> {
    if fs::read_link(link_file).ok().as_deref() == Some(link_target) {
        return Ok(());
    }
    replace_atomic(link_file, Some(link_target), true, |_| Ok(()))
}

/// Ensure `target` points to `source` via a symbolic link, falling back to an
/// atomic copy if symlink creation fails.
pub fn symlink_or_copy(source: &Path, target: &Path) -> io::Result<()> {
    if fs::read_link(target).ok().as_deref() == Some(source) {
        return Ok(());
    }
    if replace_atomic(target, Some(source), true, |_| Ok(())).is_ok() {
        return Ok(());
    }
    copy_atomic(source, target)
}

/// Recursively copy directories and regular files from `src_root` into `dst_root`
/// without following symbolic links.
///
/// Symbolic links and special files under `src_root` are skipped; regular files
/// are copied atomically.
pub fn copy_directory_tree(src_root: &Path, dst_root: &Path) -> io::Result<()> {
    copy_directory_tree_with(src_root, dst_root, copy_atomic)
}

/// Copy a tree with the caller's file replacement policy, skipping source symlinks.
pub(crate) fn copy_directory_tree_with(
    src_root: &Path,
    dst_root: &Path,
    copy: impl Fn(&Path, &Path) -> io::Result<()>,
) -> io::Result<()> {
    if !fs::metadata(src_root)?.is_dir() {
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            format!("source is not a directory: {}", src_root.display()),
        ));
    }
    let mut pending = vec![(src_root.to_path_buf(), dst_root.to_path_buf())];
    while let Some((src_dir, dst_dir)) = pending.pop() {
        reject_link(&dst_dir)?;
        fs::create_dir_all(&dst_dir)?;
        for entry in fs::read_dir(&src_dir)? {
            let entry = entry?;
            let ty = entry.file_type()?;
            let dst_child = dst_dir.join(entry.file_name());
            if ty.is_dir() {
                pending.push((entry.path(), dst_child));
            } else if ty.is_file() {
                copy(&entry.path(), &dst_child)?;
            }
        }
    }
    Ok(())
}

fn remove_file_if_exists(path: &Path) -> io::Result<()> {
    match fs::remove_file(path) {
        Err(err) if err.kind() == io::ErrorKind::NotFound => Ok(()),
        other => other,
    }
}

/// Recursively delete `path` without ever following symbolic links.
///
/// If `path` is missing, returns `Ok(())`. If `path` is a symlink (including a
/// broken symlink or a symlink to a directory), only the symlink itself is removed.
pub fn delete_tree(path: &Path) -> io::Result<()> {
    let meta = match fs::symlink_metadata(path) {
        Ok(meta) => meta,
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(()),
        Err(err) => return Err(err),
    };
    if meta.is_symlink() || !meta.is_dir() {
        return remove_file_if_exists(path);
    }
    // Extracted CD-ROM directories are read-only. Restore owner access to this
    // directory descriptor before removing its children, never following a link.
    if meta.permissions().mode() & 0o700 != 0o700 {
        let dir = File::options()
            .read(true)
            .custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW)
            .open(path)?;
        dir.set_permissions(fs::Permissions::from_mode(
            meta.permissions().mode() | 0o700,
        ))?;
    }
    for entry in fs::read_dir(path)? {
        let entry = entry?;
        let ty = entry.file_type()?;
        if ty.is_dir() {
            delete_tree(&entry.path())?;
        } else {
            remove_file_if_exists(&entry.path())?;
        }
    }
    match fs::remove_dir(path) {
        Err(err) if err.kind() == io::ErrorKind::NotFound => Ok(()),
        other => other,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::AtomicU64;

    static TEST_COUNTER: AtomicU64 = AtomicU64::new(0);

    struct TempDir {
        root: PathBuf,
    }

    impl TempDir {
        fn new(label: &str) -> Self {
            let base = std::env::temp_dir().canonicalize().unwrap();
            let root = base.join(format!(
                "umeshu-host-paths-{label}-{}-{}",
                std::process::id(),
                TEST_COUNTER.fetch_add(1, Ordering::Relaxed)
            ));
            fs::create_dir_all(&root).unwrap();
            Self { root }
        }

        fn path(&self) -> &Path {
            &self.root
        }
    }

    impl Drop for TempDir {
        fn drop(&mut self) {
            let _ = delete_tree(&self.root);
        }
    }

    #[test]
    fn location_resolves_missing_suffix_and_rejects_dangling_symlink() {
        let tmp = TempDir::new("location");
        let missing = tmp.path().join("a/b/c");
        assert_eq!(location(&missing).unwrap(), missing);

        let dangling = tmp.path().join("dangling");
        symlink(tmp.path().join("nope"), &dangling).unwrap();
        assert!(location(&dangling).is_err());
    }

    #[test]
    fn resolve_inside_dir_enforces_boundaries_and_allows_internal_links() {
        let tmp = TempDir::new("inside");
        let root = tmp.path().join("game");
        let outside = tmp.path().join("outside");
        fs::create_dir_all(root.join("sub")).unwrap();
        fs::create_dir_all(&outside).unwrap();
        fs::write(root.join("sub/data.bin"), b"ok").unwrap();
        fs::write(outside.join("secret.txt"), b"no").unwrap();

        symlink(root.join("sub/data.bin"), root.join("internal_link")).unwrap();
        symlink(outside.join("secret.txt"), root.join("escape_link")).unwrap();

        assert_eq!(
            resolve_inside_dir(&root, "internal_link").unwrap(),
            root.join("sub/data.bin")
        );
        assert!(resolve_inside_dir(&root, "escape_link").is_err());

        for bad in [
            "",
            ".",
            "..",
            "../outside/secret.txt",
            "sub/../outside",
            "/etc/passwd",
            "a\\b",
            "a\0b",
            "C:foo",
            "a//b",
            "a/",
        ] {
            let err = resolve_inside_dir(&root, bad).unwrap_err();
            assert_eq!(err.kind(), io::ErrorKind::InvalidInput, "bad path: {bad}");
        }
    }

    #[test]
    fn resolve_target_in_prefix_rejects_dir_links_and_preserves_fonts_case() {
        let tmp = TempDir::new("target");
        let prefix = tmp.path().join("prefix");
        let outside = tmp.path().join("outside");
        fs::create_dir_all(prefix.join("drive_c/windows/fonts")).unwrap();
        fs::create_dir_all(&outside).unwrap();

        // Existing lowercase `fonts` directory is reused for `drive_c/windows/Fonts/...`.
        let font_target =
            resolve_target_in_prefix(&prefix, "drive_c/windows/Fonts/umeshu_game_0.ttf").unwrap();
        assert_eq!(
            font_target,
            prefix.join("drive_c/windows/fonts/umeshu_game_0.ttf")
        );

        // Directory symlink must be rejected.
        symlink(&outside, prefix.join("redirect")).unwrap();
        assert!(resolve_target_in_prefix(&prefix, "redirect/file.txt").is_err());

        // Leaf symlink is allowed so atomic replacement replaces the link itself.
        let leaf = prefix.join("leaf.ini");
        symlink(outside.join("victim.ini"), &leaf).unwrap();
        assert_eq!(resolve_target_in_prefix(&prefix, "leaf.ini").unwrap(), leaf);

        // Prefix itself being a symlink must be rejected.
        let prefix_link = tmp.path().join("prefix_link");
        symlink(&prefix, &prefix_link).unwrap();
        assert!(resolve_target_in_prefix(&prefix_link, "config.ini").is_err());
    }

    #[test]
    fn write_and_copy_atomic_replace_leaf_symlink_without_touching_target() {
        let tmp = TempDir::new("atomic");
        let outside = tmp.path().join("outside.txt");
        fs::write(&outside, b"original").unwrap();

        let target = tmp.path().join("dir/target.txt");
        fs::create_dir_all(target.parent().unwrap()).unwrap();
        symlink(&outside, &target).unwrap();

        write_atomic(&target, b"updated").unwrap();
        assert!(!fs::symlink_metadata(&target).unwrap().is_symlink());
        assert_eq!(fs::read(&target).unwrap(), b"updated");
        assert_eq!(fs::read(&outside).unwrap(), b"original");

        let src = tmp.path().join("src.bin");
        fs::write(&src, b"copied-bytes").unwrap();
        symlink(&outside, tmp.path().join("dir/copy_target.bin")).unwrap();
        let copy_target = tmp.path().join("dir/copy_target.bin");
        copy_atomic(&src, &copy_target).unwrap();
        assert!(!fs::symlink_metadata(&copy_target).unwrap().is_symlink());
        assert_eq!(fs::read(&copy_target).unwrap(), b"copied-bytes");
        assert_eq!(fs::read(&outside).unwrap(), b"original");
    }

    #[test]
    fn stage_atomic_and_ensure_symlink_and_symlink_or_copy() {
        let tmp = TempDir::new("stage");
        let src = tmp.path().join("src.dll");
        fs::write(&src, b"payload-v1").unwrap();

        let linked = tmp.path().join("out/linked.dll");
        stage_atomic(&src, &linked, true).unwrap();
        assert_eq!(fs::read_link(&linked).unwrap(), src);
        // Repeating is a no-op.
        stage_atomic(&src, &linked, true).unwrap();
        assert_eq!(fs::read_link(&linked).unwrap(), src);

        // Switching to copy replaces the symlink with a regular file.
        stage_atomic(&src, &linked, false).unwrap();
        assert!(!fs::symlink_metadata(&linked).unwrap().is_symlink());
        assert_eq!(fs::read(&linked).unwrap(), b"payload-v1");

        // ensure_symlink replaces mismatched or broken symlinks.
        let link_file = tmp.path().join("dosdevices/c:");
        ensure_symlink(Path::new("../old"), &link_file).unwrap();
        assert_eq!(fs::read_link(&link_file).unwrap(), Path::new("../old"));
        ensure_symlink(Path::new("../drive_c"), &link_file).unwrap();
        assert_eq!(fs::read_link(&link_file).unwrap(), Path::new("../drive_c"));

        // symlink_or_copy replaces existing file with symlink.
        let sym_target = tmp.path().join("out/sym.dll");
        fs::write(&sym_target, b"stale").unwrap();
        symlink_or_copy(&src, &sym_target).unwrap();
        assert_eq!(fs::read_link(&sym_target).unwrap(), src);
    }

    #[test]
    fn copy_directory_tree_copies_files_and_skips_symlinks() {
        let tmp = TempDir::new("copy-tree");
        let src = tmp.path().join("src");
        let dst = tmp.path().join("dst");
        let outside = tmp.path().join("outside");
        fs::create_dir_all(src.join("a/b")).unwrap();
        fs::create_dir_all(&outside).unwrap();
        fs::write(src.join("root.txt"), b"root").unwrap();
        fs::write(src.join("a/b/nested.txt"), b"nested").unwrap();
        fs::write(outside.join("ext.txt"), b"external").unwrap();
        symlink(outside.join("ext.txt"), src.join("file_link")).unwrap();
        symlink(&outside, src.join("dir_link")).unwrap();

        copy_directory_tree(&src, &dst).unwrap();
        assert_eq!(fs::read(dst.join("root.txt")).unwrap(), b"root");
        assert_eq!(fs::read(dst.join("a/b/nested.txt")).unwrap(), b"nested");
        assert!(!dst.join("file_link").exists());
        assert!(!dst.join("dir_link").exists());
    }

    #[test]
    fn delete_tree_removes_broken_and_dir_symlinks_without_following() {
        let tmp = TempDir::new("delete-tree");
        let outside = tmp.path().join("outside");
        fs::create_dir_all(&outside).unwrap();
        fs::write(outside.join("keep.txt"), b"keep").unwrap();

        let tree = tmp.path().join("tree");
        fs::create_dir_all(tree.join("sub")).unwrap();
        fs::write(tree.join("sub/file.txt"), b"bye").unwrap();
        symlink(&outside, tree.join("dir_link")).unwrap();
        symlink(tmp.path().join("does-not-exist"), tree.join("broken_link")).unwrap();

        delete_tree(&tree).unwrap();
        assert!(fs::symlink_metadata(&tree).is_err());
        assert_eq!(fs::read(outside.join("keep.txt")).unwrap(), b"keep");

        // Deleting a top-level broken symlink succeeds.
        let top_broken = tmp.path().join("top_broken");
        symlink(tmp.path().join("missing"), &top_broken).unwrap();
        delete_tree(&top_broken).unwrap();
        assert!(fs::symlink_metadata(&top_broken).is_err());

        // Deleting a top-level symlink to a directory does not touch the target.
        let top_dir_link = tmp.path().join("top_dir_link");
        symlink(&outside, &top_dir_link).unwrap();
        delete_tree(&top_dir_link).unwrap();
        assert!(fs::symlink_metadata(&top_dir_link).is_err());
        assert_eq!(fs::read(outside.join("keep.txt")).unwrap(), b"keep");

        // Deleting a nonexistent path is a no-op.
        delete_tree(&tmp.path().join("nonexistent")).unwrap();
    }

    #[test]
    fn write_atomic_if_absent_preserves_file_and_rejects_symlink_or_dir() {
        let tmp = TempDir::new("if-absent");
        let file = tmp.path().join("gm.dls");
        write_atomic_if_absent(&file, b"first").unwrap();
        assert_eq!(fs::read(&file).unwrap(), b"first");

        let inode = file.metadata().unwrap().ino();
        write_atomic_if_absent(&file, b"second").unwrap();
        assert_eq!(fs::read(&file).unwrap(), b"first");
        assert_eq!(file.metadata().unwrap().ino(), inode);

        let dir = tmp.path().join("dir");
        fs::create_dir(&dir).unwrap();
        let err = write_atomic_if_absent(&dir, b"nope").unwrap_err();
        assert_eq!(err.kind(), io::ErrorKind::AlreadyExists);

        let link = tmp.path().join("link");
        symlink(tmp.path().join("missing"), &link).unwrap();
        let err = write_atomic_if_absent(&link, b"nope").unwrap_err();
        assert_eq!(err.kind(), io::ErrorKind::AlreadyExists);
    }
}
