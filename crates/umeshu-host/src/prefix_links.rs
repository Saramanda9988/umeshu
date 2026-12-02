//! 把 prefix 中与 Wine 内置模块逐字节相同的副本替换为指向共享模块的符号链接。
//!
//! wineboot 会把每个内置模块完整复制进 prefix 的 `drive_c/windows`。链接后各 prefix
//! 只保留注册表和少量私有文件。只有带写时复制保护的 wineserver（Wine 补丁 0014）才允许
//! 链接：以写方式打开指向 `WINE_DLL_DIR` 的链接前，服务端会先换成私有副本，游戏或安装
//! 程序覆盖 `system32` 中的文件不会改到共享模块。

use std::collections::HashMap;
use std::ffi::OsString;
use std::fs::{self, File};
use std::io::{self, ErrorKind, Read};
use std::os::unix::fs::symlink;
use std::path::{Path, PathBuf};

/// wineserver 带有写时复制保护时嵌入的标记。
pub const MODULE_LINKS_FEATURE: &[u8] = b"UMESHU_FEATURE_MODULE_LINKS_1";

/// 小于一个文件系统块的副本链接后几乎不省空间，保持原样。
const MIN_LINK_SIZE: u64 = 4096;

/// 一次链接的统计。
#[derive(Debug, Default, Clone, Copy, PartialEq, Eq)]
pub struct LinkReport {
    /// 本次替换为链接的文件数。
    pub linked: u64,
    /// 已经指向共享模块的链接数。
    pub already_linked: u64,
    /// 删除的失效链接数，其目标已不在共享模块目录中。
    pub removed: u64,
    /// 本次链接释放的字节数。
    pub bytes_saved: u64,
}

impl LinkReport {
    /// 序列化为 FFI 返回的 JSON。
    pub fn to_json(&self) -> String {
        serde_json::json!({
            "linked": self.linked,
            "already_linked": self.already_linked,
            "removed": self.removed,
            "bytes_saved": self.bytes_saved,
        })
        .to_string()
    }
}

/// 链接失败的原因。
#[derive(Debug)]
pub enum LinkError {
    /// wineserver 不带写时复制保护，未修改 prefix。
    Unsupported,
    /// 读写文件失败。已完成的替换保持有效，其余文件保持原样。
    Io(io::Error),
}

impl std::fmt::Display for LinkError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Self::Unsupported => write!(f, "wineserver lacks module link protection"),
            Self::Io(err) => write!(f, "{err}"),
        }
    }
}

impl From<io::Error> for LinkError {
    fn from(err: io::Error) -> Self {
        Self::Io(err)
    }
}

/// 检查 wineserver 可执行文件是否带有写时复制保护标记。
pub fn server_supports_module_links(wineserver: &Path) -> io::Result<bool> {
    let image = fs::read(wineserver)?;
    Ok(image
        .windows(MODULE_LINKS_FEATURE.len())
        .any(|window| window == MODULE_LINKS_FEATURE))
}

/// 在确认 wineserver 带有保护后，链接 `prefix/drive_c/windows` 中的内置模块副本。
///
/// `dll_dir` 是运行时的 `WINE_DLL_DIR`，其下的 `*-windows` 目录提供共享模块。调用期间
/// 不得有使用该 prefix 的 Wine 进程。
pub fn link_prefix_modules(
    prefix: &Path,
    dll_dir: &Path,
    wineserver: &Path,
) -> Result<LinkReport, LinkError> {
    if !server_supports_module_links(wineserver)? {
        return Err(LinkError::Unsupported);
    }
    let shared = dll_dir.canonicalize()?;
    let modules = index_modules(&shared)?;
    let mut report = LinkReport::default();
    let windows = prefix.join("drive_c/windows");
    if windows.is_dir() {
        link_dir(&windows, &shared, &modules, &mut report)?;
    }
    Ok(report)
}

/// 按文件大小索引共享模块，比较内容前先用大小筛选候选。
fn index_modules(shared: &Path) -> io::Result<HashMap<u64, Vec<PathBuf>>> {
    let mut modules: HashMap<u64, Vec<PathBuf>> = HashMap::new();
    for arch in fs::read_dir(shared)? {
        let arch = arch?;
        if !arch.file_type()?.is_dir() || !arch.file_name().to_string_lossy().ends_with("-windows")
        {
            continue;
        }
        for entry in fs::read_dir(arch.path())? {
            let entry = entry?;
            if !entry.file_type()?.is_file() {
                continue;
            }
            let size = entry.metadata()?.len();
            if size >= MIN_LINK_SIZE {
                modules.entry(size).or_default().push(entry.path());
            }
        }
    }
    Ok(modules)
}

fn link_dir(
    dir: &Path,
    shared: &Path,
    modules: &HashMap<u64, Vec<PathBuf>>,
    report: &mut LinkReport,
) -> io::Result<()> {
    for entry in fs::read_dir(dir)? {
        let entry = entry?;
        let path = entry.path();
        let kind = entry.file_type()?;
        if kind.is_dir() {
            link_dir(&path, shared, modules, report)?;
        } else if kind.is_symlink() {
            let target = fs::read_link(&path)?;
            if target.starts_with(shared) {
                if target.exists() {
                    report.already_linked += 1;
                } else {
                    fs::remove_file(&path)?;
                    report.removed += 1;
                }
            }
        } else if kind.is_file() {
            let size = entry.metadata()?.len();
            let Some(candidates) = modules.get(&size) else {
                continue;
            };
            for module in candidates {
                if same_contents(&path, module)? {
                    replace_with_link(&path, module)?;
                    report.linked += 1;
                    report.bytes_saved += size;
                    break;
                }
            }
        }
    }
    Ok(())
}

fn same_contents(a: &Path, b: &Path) -> io::Result<bool> {
    let mut a = File::open(a)?;
    let mut b = File::open(b)?;
    let mut buf_a = vec![0u8; 64 * 1024];
    let mut buf_b = vec![0u8; 64 * 1024];
    loop {
        let n = read_full(&mut a, &mut buf_a)?;
        if read_full(&mut b, &mut buf_b[..n])? != n || buf_a[..n] != buf_b[..n] {
            return Ok(false);
        }
        if n < buf_a.len() {
            // 大小已在索引时相等，两者同时读完。
            return Ok(true);
        }
    }
}

fn read_full(file: &mut File, buf: &mut [u8]) -> io::Result<usize> {
    let mut filled = 0;
    while filled < buf.len() {
        match file.read(&mut buf[filled..]) {
            Ok(0) => break,
            Ok(n) => filled += n,
            Err(err) if err.kind() == ErrorKind::Interrupted => {}
            Err(err) => return Err(err),
        }
    }
    Ok(filled)
}

/// 在同一目录建好链接再改名覆盖，任何时刻该路径都是完整的文件或链接。
fn replace_with_link(path: &Path, module: &Path) -> io::Result<()> {
    let dir = path
        .parent()
        .ok_or_else(|| io::Error::from(ErrorKind::InvalidInput))?;
    let mut name = OsString::from(".");
    name.push(
        path.file_name()
            .ok_or_else(|| io::Error::from(ErrorKind::InvalidInput))?,
    );
    name.push(".umeshu-link");
    let temp = dir.join(name);
    match fs::remove_file(&temp) {
        Err(err) if err.kind() != ErrorKind::NotFound => return Err(err),
        _ => {}
    }
    symlink(module, &temp)?;
    if let Err(err) = fs::rename(&temp, path) {
        let _ = fs::remove_file(&temp);
        return Err(err);
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::process::Command;

    struct Fixture {
        root: PathBuf,
        dll_dir: PathBuf,
        prefix: PathBuf,
        server: PathBuf,
    }

    impl Fixture {
        fn new() -> Self {
            let temp = Command::new("mktemp").arg("-d").output().unwrap();
            assert!(temp.status.success());
            let root = PathBuf::from(std::str::from_utf8(&temp.stdout).unwrap().trim_end())
                .canonicalize()
                .unwrap();
            let dll_dir = root.join("wine/lib/wine");
            let prefix = root.join("prefix");
            for dir in ["i386-windows", "aarch64-windows", "aarch64-unix"] {
                fs::create_dir_all(dll_dir.join(dir)).unwrap();
            }
            for dir in ["system32", "syswow64", "winsxs/x86_common-controls"] {
                fs::create_dir_all(prefix.join("drive_c/windows").join(dir)).unwrap();
            }
            let server = root.join("libwineserver.so");
            let mut image = b"\x7fELF padding ".to_vec();
            image.extend_from_slice(MODULE_LINKS_FEATURE);
            image.extend_from_slice(b"\0 trailer");
            fs::write(&server, image).unwrap();
            Self {
                root,
                dll_dir,
                prefix,
                server,
            }
        }

        fn module(&self, rel: &str, seed: u8, size: usize) -> PathBuf {
            let path = self.dll_dir.join(rel);
            fs::write(&path, contents(seed, size)).unwrap();
            path
        }

        fn windows(&self, rel: &str) -> PathBuf {
            self.prefix.join("drive_c/windows").join(rel)
        }

        fn link(&self) -> Result<LinkReport, LinkError> {
            link_prefix_modules(&self.prefix, &self.dll_dir, &self.server)
        }
    }

    impl Drop for Fixture {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.root);
        }
    }

    fn contents(seed: u8, size: usize) -> Vec<u8> {
        (0..size)
            .map(|i| (i as u8).wrapping_mul(31).wrapping_add(seed))
            .collect()
    }

    fn is_link(path: &Path) -> bool {
        fs::symlink_metadata(path).unwrap().file_type().is_symlink()
    }

    #[test]
    fn links_identical_copies_and_keeps_everything_else() {
        let fx = Fixture::new();
        let user32 = fx.module("i386-windows/user32.dll", 1, 200_000);
        let user64 = fx.module("aarch64-windows/user32.dll", 2, 300_000);
        let comctl = fx.module("i386-windows/comctl32_v6.dll", 3, 70_000);
        fx.module("aarch64-unix/ntdll.so", 4, 50_000);
        fx.module("i386-windows/tiny.dll", 5, 100);

        fs::write(fx.windows("syswow64/user32.dll"), contents(1, 200_000)).unwrap();
        fs::write(fx.windows("system32/user32.dll"), contents(2, 300_000)).unwrap();
        fs::write(
            fx.windows("winsxs/x86_common-controls/comctl32.dll"),
            contents(3, 70_000),
        )
        .unwrap();
        // 同样大小但内容不同：游戏或安装程序写入的原生版本。
        let mut native = contents(1, 200_000);
        native[150_000] ^= 0xff;
        fs::write(fx.windows("syswow64/d3dx9_43.dll"), &native).unwrap();
        fs::write(fx.windows("system32/ntdll.so"), contents(4, 50_000)).unwrap();
        fs::write(fx.windows("syswow64/tiny.dll"), contents(5, 100)).unwrap();
        fs::write(fx.windows("win.ini"), b"[fonts]\r\n").unwrap();

        let report = fx.link().unwrap();
        assert_eq!(report.linked, 3);
        assert_eq!(report.bytes_saved, 570_000);
        assert_eq!(
            fs::read_link(fx.windows("syswow64/user32.dll")).unwrap(),
            user32
        );
        assert_eq!(
            fs::read_link(fx.windows("system32/user32.dll")).unwrap(),
            user64
        );
        assert_eq!(
            fs::read_link(fx.windows("winsxs/x86_common-controls/comctl32.dll")).unwrap(),
            comctl
        );
        for rel in [
            "syswow64/d3dx9_43.dll",
            "system32/ntdll.so",
            "syswow64/tiny.dll",
            "win.ini",
        ] {
            assert!(!is_link(&fx.windows(rel)), "{rel} must stay a regular file");
        }
        assert_eq!(
            fs::read(fx.windows("syswow64/d3dx9_43.dll")).unwrap(),
            native
        );
        assert_eq!(
            fs::read(fx.windows("syswow64/user32.dll")).unwrap(),
            contents(1, 200_000)
        );
        let leftovers = fs::read_dir(fx.windows("syswow64"))
            .unwrap()
            .filter(|e| {
                e.as_ref()
                    .unwrap()
                    .file_name()
                    .to_string_lossy()
                    .contains("umeshu-link")
            })
            .count();
        assert_eq!(leftovers, 0);

        let again = fx.link().unwrap();
        assert_eq!(
            again,
            LinkReport {
                already_linked: 3,
                ..LinkReport::default()
            }
        );
    }

    #[test]
    fn removes_links_to_modules_that_no_longer_exist() {
        let fx = Fixture::new();
        let old = fx.module("i386-windows/removed.dll", 6, 10_000);
        symlink(&old, fx.windows("syswow64/removed.dll")).unwrap();
        fs::remove_file(&old).unwrap();
        let outside = fx.root.join("outside.dll");
        symlink(&outside, fx.windows("syswow64/outside.dll")).unwrap();

        let report = fx.link().unwrap();
        assert_eq!(report.removed, 1);
        assert!(fs::symlink_metadata(fx.windows("syswow64/removed.dll")).is_err());
        assert!(
            is_link(&fx.windows("syswow64/outside.dll")),
            "links outside the runtime are not ours"
        );
    }

    #[test]
    fn refuses_without_protected_wineserver() {
        let fx = Fixture::new();
        fx.module("i386-windows/user32.dll", 1, 200_000);
        fs::write(fx.windows("syswow64/user32.dll"), contents(1, 200_000)).unwrap();
        fs::write(&fx.server, b"\x7fELF without the marker").unwrap();

        assert!(matches!(fx.link(), Err(LinkError::Unsupported)));
        assert!(!is_link(&fx.windows("syswow64/user32.dll")));
    }

    #[test]
    fn tolerates_prefix_without_windows_dir() {
        let fx = Fixture::new();
        fs::remove_dir_all(fx.prefix.join("drive_c")).unwrap();
        assert_eq!(fx.link().unwrap(), LinkReport::default());
    }

    #[test]
    fn compares_files_larger_than_one_buffer() {
        let fx = Fixture::new();
        let module = fx.module("i386-windows/big.dll", 7, 64 * 1024 * 3);
        let copy = fx.windows("syswow64/big.dll");
        fs::write(&copy, contents(7, 64 * 1024 * 3)).unwrap();
        assert!(same_contents(&copy, &module).unwrap());
        let mut tail = contents(7, 64 * 1024 * 3);
        *tail.last_mut().unwrap() ^= 1;
        fs::write(&copy, tail).unwrap();
        assert!(!same_contents(&copy, &module).unwrap());
    }
}
