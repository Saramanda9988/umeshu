//! Private per-game Wine prefix inventory, locking, and save-directory discovery.

use crate::paths::{delete_tree, location, reject_link, resolve_target_in_prefix};
use serde::Serialize;
use std::fs::{self, File};
use std::io;
use std::os::fd::AsRawFd;
use std::os::unix::fs::MetadataExt;
use std::path::{Path, PathBuf};

/// Inventory entry for one Wine prefix.
#[derive(Debug, Clone, PartialEq, Eq, Serialize)]
pub struct PrefixInfo {
    /// Manager's prefix identifier.
    pub prefix_id: String,
    /// Absolute prefix directory.
    pub dir: PathBuf,
    /// Sum of regular file sizes, excluding symbolic links.
    pub size_bytes: u64,
    /// Directory modification time in milliseconds since the Unix epoch.
    pub last_modified_ms: u128,
    /// Whether initialization completed successfully.
    pub initialized: bool,
    /// Existing Wine user directories commonly used for saved games.
    pub save_dirs: Vec<PathBuf>,
}

/// Advisory lock guard held on a prefix directory throughout preparation,
/// gameplay, reset, or deletion.
///
/// Prevents a concurrent process from resetting or deleting a prefix while it is
/// actively in use.
#[derive(Debug)]
pub struct PrefixLock(File);

impl Drop for PrefixLock {
    fn drop(&mut self) {
        // Unlock explicitly: a concurrently spawned child can briefly share this
        // open file description, which would otherwise keep the lock held after close.
        let _ = flock_raw(self.0.as_raw_fd(), libc::LOCK_UN);
    }
}

/// Use `flock(2)` directly because Rust's `File::try_lock()` returns
/// `ErrorKind::Unsupported` on Android even though Bionic provides `flock`.
fn flock_raw(fd: std::os::fd::RawFd, op: libc::c_int) -> io::Result<()> {
    loop {
        // SAFETY: `fd` is an open file descriptor owned by `File`; `flock` only
        // mutates kernel advisory lock state on that open file description.
        let rc = unsafe { libc::flock(fd, op) };
        if rc == 0 {
            return Ok(());
        }
        let err = io::Error::last_os_error();
        if err.kind() == io::ErrorKind::Interrupted {
            continue;
        }
        return Err(err);
    }
}

/// Acquire a non-blocking exclusive advisory lock on `dir`.
///
/// Rejects symlinks and verifies after locking that `dir` still refers to the
/// same directory inode.
pub fn lock_prefix(dir: &Path) -> io::Result<PrefixLock> {
    reject_link(dir)?;
    let file = File::open(dir)?;
    flock_raw(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB).map_err(|err| {
        if err.kind() == io::ErrorKind::WouldBlock {
            io::Error::new(
                io::ErrorKind::WouldBlock,
                format!("cannot lock prefix {}: already locked", dir.display()),
            )
        } else {
            io::Error::new(
                err.kind(),
                format!("cannot lock prefix {}: {err}", dir.display()),
            )
        }
    })?;
    let locked = file.metadata()?;
    let named = fs::symlink_metadata(dir)?;
    if !named.is_dir() || (locked.dev(), locked.ino()) != (named.dev(), named.ino()) {
        return Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            "prefix changed while acquiring lock",
        ));
    }
    Ok(PrefixLock(file))
}

/// Sanitize an arbitrary string into a safe prefix directory name.
///
/// Retains only ASCII `[a-zA-Z0-9._-]` characters and falls back to `"default"`
/// if the result is empty, `"."`, or `".."`.
pub fn safe_prefix_id(id: &str) -> String {
    let filtered: String = id
        .chars()
        .filter(|ch| ch.is_ascii_alphanumeric() || matches!(ch, '.' | '_' | '-'))
        .collect();
    if filtered.is_empty() || filtered == "." || filtered == ".." {
        "default".to_string()
    } else {
        filtered
    }
}

/// A manager-owned root directory containing one subdirectory per Wine prefix.
#[derive(Debug, Clone)]
pub struct PrefixStore {
    root: PathBuf,
}

impl PrefixStore {
    /// Open a prefix store rooted at `root` without creating it on disk.
    pub fn new(root: &Path) -> io::Result<Self> {
        reject_link(root)?;
        Ok(Self {
            root: location(root)?,
        })
    }

    /// Validate a single prefix identifier strictly and resolve its directory.
    ///
    /// Rejects empty names, `.`, `..`, path separators, NUL bytes, and symlinks
    /// at either the store root or the resolved prefix path.
    pub fn prefix_dir(&self, id: &str) -> io::Result<PathBuf> {
        if id.is_empty() || id == "." || id == ".." || id.contains(['/', '\\', '\0']) {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                format!("invalid prefix id: {id}"),
            ));
        }
        reject_link(&self.root)?;
        let dir = self.root.join(id);
        reject_link(&dir)?;
        Ok(dir)
    }

    /// Sanitize `id` via [`safe_prefix_id`] and resolve its directory through
    /// [`Self::prefix_dir`].
    pub fn prefix_dir_sanitized(&self, id: &str) -> io::Result<PathBuf> {
        let safe = safe_prefix_id(id);
        self.prefix_dir(&safe)
    }

    /// List managed prefixes sorted by `prefix_id`. Returns an empty list if the
    /// store root does not exist yet.
    pub fn list_prefixes(&self) -> io::Result<Vec<PrefixInfo>> {
        reject_link(&self.root)?;
        let mut prefixes = Vec::new();
        let entries = match fs::read_dir(&self.root) {
            Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(prefixes),
            other => other?,
        };
        for entry in entries {
            let entry = entry?;
            if entry.file_type()?.is_dir()
                && let Some(id) = entry.file_name().to_str()
            {
                prefixes.push(self.get_prefix(id)?);
            }
        }
        prefixes.sort_by(|a, b| a.prefix_id.cmp(&b.prefix_id));
        Ok(prefixes)
    }

    /// Read the inventory metadata and save locations for an existing prefix.
    ///
    /// Returns [`io::ErrorKind::NotFound`] if the prefix directory does not exist.
    pub fn get_prefix(&self, id: &str) -> io::Result<PrefixInfo> {
        self.get_prefix_opt(id)?.ok_or_else(|| {
            io::Error::new(
                io::ErrorKind::NotFound,
                format!("prefix does not exist: {id}"),
            )
        })
    }

    /// Read the inventory metadata for `id`, returning `Ok(None)` when the prefix
    /// directory does not exist.
    pub fn get_prefix_opt(&self, id: &str) -> io::Result<Option<PrefixInfo>> {
        let dir = self.prefix_dir(id)?;
        match fs::symlink_metadata(&dir) {
            Ok(meta) if meta.is_dir() => {}
            Ok(_) => return Ok(None),
            Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(None),
            Err(err) => return Err(err),
        }

        let mut size_bytes = 0u64;
        let mut pending = vec![dir.clone()];
        while let Some(directory) = pending.pop() {
            for entry in fs::read_dir(directory)? {
                let entry = entry?;
                let ty = entry.file_type()?;
                if ty.is_dir() {
                    pending.push(entry.path());
                } else if ty.is_file() {
                    size_bytes += entry.metadata()?.len();
                }
            }
        }
        let last_modified_ms = dir
            .metadata()?
            .modified()?
            .duration_since(std::time::UNIX_EPOCH)
            .unwrap_or_default()
            .as_millis();
        let initialized = ["system.reg", ".umeshu-prefix-v2"]
            .iter()
            .all(|name| fs::symlink_metadata(dir.join(name)).is_ok_and(|meta| meta.is_file()));
        let save_dirs = discover_save_dirs(&dir)?;
        Ok(Some(PrefixInfo {
            prefix_id: id.to_owned(),
            dir,
            size_bytes,
            last_modified_ms,
            initialized,
            save_dirs,
        }))
    }

    /// Delete an inactive prefix and its contents without following symbolic links.
    ///
    /// Acquires [`lock_prefix`] before removing the directory tree. If the prefix
    /// does not exist, returns `Ok(())`.
    pub fn delete_prefix(&self, id: &str) -> io::Result<()> {
        let dir = self.prefix_dir(id)?;
        if !dir.try_exists()? {
            return Ok(());
        }
        let _guard = lock_prefix(&dir)?;
        delete_tree(&dir)
    }

    /// Empty an inactive prefix directory so it will be re-initialized on the
    /// next launch, returning its refreshed [`PrefixInfo`].
    pub fn reset_prefix(&self, id: &str) -> io::Result<PrefixInfo> {
        let dir = self.prefix_dir(id)?;
        fs::create_dir_all(&dir)?;
        let _guard = lock_prefix(&dir)?;
        for item in fs::read_dir(&dir)? {
            let item = item?;
            delete_tree(&item.path())?;
        }
        self.get_prefix(id)
    }

    /// Find existing save directories for one managed prefix.
    pub fn discover_save_dirs(&self, id: &str) -> io::Result<Vec<PathBuf>> {
        discover_save_dirs(&self.prefix_dir(id)?)
    }
}

/// Find existing save locations under `drive_c/users`, excluding Wine links into
/// the host's home directory or any other symlinked path.
pub fn discover_save_dirs(prefix: &Path) -> io::Result<Vec<PathBuf>> {
    let mut saves = Vec::new();
    let users = resolve_target_in_prefix(prefix, "drive_c/users")?;
    reject_link(&users)?;
    let entries = match fs::read_dir(&users) {
        Err(err) if err.kind() == io::ErrorKind::NotFound => return Ok(saves),
        other => other?,
    };
    for entry in entries {
        let entry = entry?;
        if !entry.file_type()?.is_dir() {
            continue;
        }
        for name in [
            "Saved Games",
            "Documents",
            "My Documents",
            "AppData/Local",
            "AppData/LocalLow",
            "AppData/Roaming",
        ] {
            let candidate = entry.path().join(name);
            if candidate.is_dir() && candidate.canonicalize()? == candidate {
                saves.push(candidate);
            }
        }
    }
    saves.sort();
    Ok(saves)
}

/// Include existing game-local save folders without following links or
/// traversing unrelated game assets. The prefix-only inventory stays unchanged.
pub fn discover_save_dirs_with_game_dir(
    prefix: &Path,
    game_dir: &Path,
) -> io::Result<Vec<PathBuf>> {
    let mut saves = discover_save_dirs(prefix)?;
    reject_link(game_dir)?;
    let root = location(game_dir)?;
    let mut dirs = vec![root.clone()];
    while let Some(dir) = dirs.pop() {
        let entries = match fs::read_dir(&dir) {
            Err(err) if err.kind() == io::ErrorKind::NotFound => continue,
            other => other?,
        };
        for entry in entries {
            let entry = entry?;
            if !entry.file_type()?.is_dir() {
                continue;
            }
            let name = entry.file_name().to_ascii_lowercase();
            match name.to_str() {
                Some("data") if dir == root => dirs.push(entry.path()),
                Some("save" | "saves" | "savedata" | "save_data" | "savegame" | "savegames") => {
                    saves.push(entry.path())
                }
                _ => {}
            }
        }
    }
    saves.sort();
    saves.dedup();
    Ok(saves)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::symlink;
    use std::sync::atomic::{AtomicU64, Ordering};

    static TEST_COUNTER: AtomicU64 = AtomicU64::new(0);

    struct TempDir {
        root: PathBuf,
    }

    impl TempDir {
        fn new(label: &str) -> Self {
            let base = std::env::temp_dir().canonicalize().unwrap();
            let root = base.join(format!(
                "umeshu-host-store-{label}-{}-{}",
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
    fn safe_prefix_id_matches_android_rules() {
        assert_eq!(safe_prefix_id("my-game_1.0"), "my-game_1.0");
        assert_eq!(safe_prefix_id("a/b\\c:d e"), "abcde");
        assert_eq!(safe_prefix_id(""), "default");
        assert_eq!(safe_prefix_id("."), "default");
        assert_eq!(safe_prefix_id(".."), "default");
        assert_eq!(safe_prefix_id("../.."), "....");
        assert_eq!(safe_prefix_id("///"), "default");
        assert_eq!(safe_prefix_id("日本語"), "default");
    }

    #[test]
    fn store_inventory_saves_reset_and_delete_skip_symlinks() {
        let tmp = TempDir::new("inventory");
        let outside = tmp.path().join("outside");
        fs::create_dir_all(&outside).unwrap();
        fs::write(outside.join("keep.bin"), b"1234567890").unwrap();

        let store = PrefixStore::new(&tmp.path().join("prefixes")).unwrap();
        assert!(store.list_prefixes().unwrap().is_empty());
        assert!(store.get_prefix_opt("novel").unwrap().is_none());
        assert_eq!(
            store.get_prefix("novel").unwrap_err().kind(),
            io::ErrorKind::NotFound
        );

        let prefix = store.reset_prefix("novel").unwrap().dir;
        let user = prefix.join("drive_c/users/wine");
        fs::create_dir_all(user.join("AppData/LocalLow")).unwrap();
        fs::create_dir(user.join("Saved Games")).unwrap();
        symlink(&outside, user.join("Documents")).unwrap();
        symlink(outside.join("keep.bin"), prefix.join("linked.bin")).unwrap();
        symlink(tmp.path().join("missing"), prefix.join("broken_link")).unwrap();
        fs::write(prefix.join("system.reg"), b"registry").unwrap();
        fs::write(prefix.join(".umeshu-prefix-v2"), b"2\n").unwrap();

        let info = store.get_prefix("novel").unwrap();
        assert!(info.initialized);
        assert_eq!(info.size_bytes, 10);
        assert_eq!(
            info.save_dirs,
            vec![user.join("AppData/LocalLow"), user.join("Saved Games")]
        );
        assert_eq!(store.list_prefixes().unwrap(), vec![info]);
        assert_eq!(
            store.discover_save_dirs("novel").unwrap(),
            vec![user.join("AppData/LocalLow"), user.join("Saved Games")]
        );

        for invalid in ["", ".", "..", "a/b", "../outside", "a\\b", "a\0b"] {
            assert!(store.prefix_dir(invalid).is_err());
            assert!(store.delete_prefix(invalid).is_err());
        }
        assert_eq!(
            store.prefix_dir_sanitized("../outside!").unwrap(),
            tmp.path().join("prefixes/..outside")
        );
        assert_eq!(
            store.prefix_dir_sanitized("..").unwrap(),
            tmp.path().join("prefixes/default")
        );

        symlink(&outside, tmp.path().join("prefixes/escape")).unwrap();
        assert!(store.reset_prefix("escape").is_err());
        assert!(store.delete_prefix("escape").is_err());

        let reset = store.reset_prefix("novel").unwrap();
        assert!(!reset.initialized);
        assert_eq!(reset.size_bytes, 0);
        assert_eq!(fs::read_dir(&prefix).unwrap().count(), 0);
        assert_eq!(fs::read(outside.join("keep.bin")).unwrap(), b"1234567890");

        store.delete_prefix("novel").unwrap();
        assert!(store.list_prefixes().unwrap().is_empty());
        assert_eq!(fs::read(outside.join("keep.bin")).unwrap(), b"1234567890");
    }

    #[test]
    fn lock_prefix_blocks_concurrent_lock_and_delete() {
        let tmp = TempDir::new("lock");
        let store = PrefixStore::new(&tmp.path().join("prefixes")).unwrap();
        let dir = store.reset_prefix("active").unwrap().dir;

        let guard = lock_prefix(&dir).unwrap();
        let err = lock_prefix(&dir).unwrap_err();
        assert_eq!(err.kind(), io::ErrorKind::WouldBlock);
        assert!(store.delete_prefix("active").is_err());
        assert!(store.reset_prefix("active").is_err());

        drop(guard);
        store.delete_prefix("active").unwrap();
        assert!(store.get_prefix_opt("active").unwrap().is_none());
    }

    #[test]
    fn game_saves_are_read_only_and_skip_links_and_unrelated_folders() {
        let tmp = TempDir::new("game-saves");
        let prefix = tmp.path().join("prefix");
        let game = tmp.path().join("game");
        let user = prefix.join("drive_c/users/game/Documents");
        fs::create_dir_all(&user).unwrap();
        for name in [
            "Data/SaVe",
            "SaveData",
            "saves",
            "assets/save",
            "Data/data/save",
        ] {
            fs::create_dir_all(game.join(name)).unwrap();
        }
        symlink(&user, game.join("save")).unwrap();
        fs::write(game.join("savegame"), b"file").unwrap();
        let mut expected = vec![
            user.clone(),
            game.join("Data/SaVe"),
            game.join("SaveData"),
            game.join("saves"),
        ];
        expected.sort();
        assert_eq!(
            discover_save_dirs_with_game_dir(&prefix, &game).unwrap(),
            expected
        );
        assert_eq!(discover_save_dirs(&prefix).unwrap(), [user]);
        let absent = tmp.path().join("absent");
        assert!(
            discover_save_dirs_with_game_dir(&absent, &absent)
                .unwrap()
                .is_empty()
        );
        assert!(!absent.exists());
        assert_eq!(fs::read(game.join("savegame")).unwrap(), b"file");
    }
}
