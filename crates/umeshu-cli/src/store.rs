//! Private per-game Wine prefix directories.
use crate::{
    Result,
    paths::{location, reject_link, resolve_target_in_prefix},
};
use serde::Serialize;
use std::{
    fs::{self, File},
    io,
    os::unix::fs::MetadataExt,
    path::{Path, PathBuf},
};

/// A manager-owned directory containing one subdirectory per prefix.
pub struct PrefixStore {
    root: PathBuf,
}

/// Inventory entry for one prefix.
#[derive(Debug, Serialize)]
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

/// Hold this guard throughout preparation and gameplay. A different plugin process
/// cannot reset the prefix or kill a server shared with an active session.
pub(crate) struct PrefixLock(File);

impl Drop for PrefixLock {
    fn drop(&mut self) {
        // Unlock explicitly: a concurrently spawned child can briefly share this
        // open file description, which would otherwise keep the lock held after close.
        let _ = self.0.unlock();
    }
}

pub(crate) fn lock_prefix(dir: &Path) -> Result<PrefixLock> {
    reject_link(dir)?;
    let file = File::open(dir)?;
    file.try_lock()
        .map_err(|e| format!("cannot lock prefix {}: {e}", dir.display()))?;
    let locked = file.metadata()?;
    let named = fs::symlink_metadata(dir)?;
    if !named.is_dir() || (locked.dev(), locked.ino()) != (named.dev(), named.ino()) {
        return Err("prefix changed while acquiring lock".into());
    }
    Ok(PrefixLock(file))
}

impl PrefixStore {
    /// Open the store without creating it.
    pub fn new(root: &Path) -> Result<Self> {
        reject_link(root)?;
        Ok(Self {
            root: location(root)?,
        })
    }

    /// Validate a single prefix identifier and resolve its directory.
    pub fn prefix_dir(&self, id: &str) -> Result<PathBuf> {
        if id.is_empty() || id == "." || id == ".." || id.contains(['/', '\\', '\0']) {
            return Err(format!("invalid prefix id: {id}").into());
        }
        reject_link(&self.root)?;
        let dir = self.root.join(id);
        reject_link(&dir)?;
        Ok(dir)
    }

    /// List prefixes in identifier order. An absent store is empty.
    pub fn list_prefixes(&self) -> Result<Vec<PrefixInfo>> {
        let mut prefixes = Vec::new();
        let entries = match fs::read_dir(&self.root) {
            Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(prefixes),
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

    /// Read the state and save locations of an existing prefix.
    pub fn get_prefix(&self, id: &str) -> Result<PrefixInfo> {
        let dir = self.prefix_dir(id)?;
        if !dir.is_dir() {
            return Err(format!("prefix does not exist: {id}").into());
        }
        let mut size_bytes = 0;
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
            .duration_since(std::time::UNIX_EPOCH)?
            .as_millis();
        Ok(PrefixInfo {
            prefix_id: id.to_owned(),
            initialized: ["system.reg", ".umeshu-prefix-v2"]
                .iter()
                .all(|n| fs::symlink_metadata(dir.join(n)).is_ok_and(|m| m.is_file())),
            save_dirs: discover_save_dirs(&dir)?,
            dir,
            size_bytes,
            last_modified_ms,
        })
    }

    /// Find existing save directories for one managed prefix.
    pub fn discover_save_dirs(&self, id: &str) -> Result<Vec<PathBuf>> {
        discover_save_dirs(&self.prefix_dir(id)?)
    }

    /// Delete an inactive prefix, including its saved games.
    pub fn delete_prefix(&self, id: &str) -> Result<()> {
        let dir = self.prefix_dir(id)?;
        if !dir.try_exists()? {
            return Ok(());
        }
        let _guard = lock_prefix(&dir)?;
        Ok(fs::remove_dir_all(dir)?)
    }

    /// Empty an inactive prefix for initialization on the next launch.
    pub fn reset_prefix(&self, id: &str) -> Result<PrefixInfo> {
        let dir = self.prefix_dir(id)?;
        fs::create_dir_all(&dir)?;
        let _guard = lock_prefix(&dir)?;
        for item in fs::read_dir(&dir)? {
            let item = item?;
            if item.file_type()?.is_dir() {
                fs::remove_dir_all(item.path())?;
            } else {
                fs::remove_file(item.path())?;
            }
        }
        self.get_prefix(id)
    }
}

/// Find save locations under drive_c/users, excluding Wine links into the host's home.
pub fn discover_save_dirs(prefix: &Path) -> Result<Vec<PathBuf>> {
    let mut saves = Vec::new();
    let users = resolve_target_in_prefix(prefix, "drive_c/users")?;
    reject_link(&users)?;
    let entries = match fs::read_dir(&users) {
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(saves),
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
