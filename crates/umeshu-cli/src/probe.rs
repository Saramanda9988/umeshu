//! Locate desktop Wine tools and collect planner capabilities.

use serde::Serialize;
use std::{
    env, fs,
    os::unix::fs::PermissionsExt,
    path::{Path, PathBuf},
    process::{Command, Stdio},
};
use umeshu_launch::{AvailableComponents, DeviceCaps, HostArch, Platform, SystemFontInfo};

/// Tool and component locations resolved once for a desktop request.
#[derive(Debug, Clone)]
pub struct Runtime {
    /// Executable Wine loader, when available.
    pub wine: Option<PathBuf>,
    /// Executable wineserver, when available.
    pub wineserver: Option<PathBuf>,
    /// Root of the optional staged component tree.
    pub runtime_dir: Option<PathBuf>,
}

fn executable(path: &Path) -> bool {
    fs::metadata(path).is_ok_and(|m| m.is_file() && m.permissions().mode() & 0o111 != 0)
}

fn locate(
    explicit: Option<&Path>,
    vars: &[&str],
    names: &[&str],
    dirs: &[PathBuf],
) -> Option<PathBuf> {
    let configured = explicit.map(Path::to_owned).or_else(|| {
        vars.iter()
            .find_map(|key| env::var_os(key).map(PathBuf::from))
    });
    let candidates = match configured {
        Some(path) if path.components().count() == 1 && !path.is_absolute() => {
            dirs.iter().map(|d| d.join(&path)).collect()
        }
        Some(path) => vec![path],
        None => dirs
            .iter()
            .flat_map(|d| names.iter().map(move |n| d.join(n)))
            .collect(),
    };
    candidates
        .into_iter()
        .find(|p| executable(p))
        .and_then(|p| std::path::absolute(p).ok())
}

impl Runtime {
    /// Discover Wine and staged assets. Explicit and environment selections are authoritative.
    pub fn discover(
        wine: Option<&Path>,
        server: Option<&Path>,
        runtime_dir: Option<&Path>,
    ) -> Self {
        let mut dirs: Vec<_> = env::var_os("PATH")
            .iter()
            .flat_map(env::split_paths)
            .collect();
        if cfg!(target_os = "macos") {
            dirs.extend(
                [
                    "/opt/homebrew/bin",
                    "/usr/local/bin",
                    "/Applications/Wine Stable.app/Contents/Resources/wine/bin",
                    "/Applications/Wine Devel.app/Contents/Resources/wine/bin",
                    "/Applications/Wine Staging.app/Contents/Resources/wine/bin",
                ]
                .map(PathBuf::from),
            );
        }
        let wine = locate(
            wine,
            &["UMESHU_WINE", "WINELOADER"],
            &["wine", "wine64"],
            &dirs,
        );
        if let Some(parent) = wine.as_deref().and_then(Path::parent) {
            dirs.insert(0, parent.to_owned());
        }
        Self {
            wine,
            wineserver: locate(server, &["WINESERVER"], &["wineserver"], &dirs),
            runtime_dir: runtime_dir
                .map(Path::to_owned)
                .or_else(|| env::var_os("UMESHU_RUNTIME_DIR").map(PathBuf::from)),
        }
    }

    /// Query plugin metadata. Only this operation invokes Wine for its version.
    pub fn info(&self) -> DesktopBackendInfo {
        let missing_components = [("wine", &self.wine), ("wineserver", &self.wineserver)]
            .into_iter()
            .filter_map(|(name, path)| path.is_none().then_some(name))
            .collect::<Vec<_>>();
        let wine_version = self
            .wine
            .as_ref()
            .and_then(|p| {
                Command::new(p)
                    .arg("--version")
                    .stdin(Stdio::null())
                    .output()
                    .ok()
            })
            .filter(|o| o.status.success())
            .map(|o| String::from_utf8_lossy(&o.stdout).trim().to_owned());
        DesktopBackendInfo {
            backend_id: "umeshu",
            display_name: "Umeshu",
            version: env!("CARGO_PKG_VERSION"),
            protocol_version: 1,
            platform: platform(),
            host_arch: arch(),
            wine_binary: self.wine.clone(),
            wineserver_binary: self.wineserver.clone(),
            wine_version,
            ready: missing_components.is_empty(),
            missing_components,
            supported_guest_archs: ["x86", "x64"],
        }
    }

    /// Probe page size, optional components and desktop fallback fonts without executing Wine.
    pub fn caps(&self) -> DeviceCaps {
        let has = |name: &str| {
            self.runtime_dir
                .as_ref()
                .is_some_and(|r| r.join(name).is_file())
        };
        let dxvk = |arch: &str| {
            ["d3d9", "d3d11", "dxgi"]
                .iter()
                .all(|dll| has(&format!("dxvk/{arch}/{dll}.dll")))
        };
        let dxvk_x86_native = ["d3d11", "dxgi"]
            .iter()
            .all(|dll| has(&format!("dxvk/x32-native/{dll}.dll")))
            && (has("libwine_dxvk_native.so")
                || has("wine/lib/wine/aarch64-unix/dxvk_native.so"));
        let wine_vulkan = has("wine/lib/wine/aarch64-unix/winevulkan.so")
            || has("libwine_winevulkan.so");
        let opengl_native = has("libumeshu_gl.so");
        let mesa_zink = has("libEGL_mesa.so")
            || has("libgallium_dri.so")
            || has("zink_dri.so");
        // SAFETY: sysconf takes a constant selector and has no pointer arguments.
        let size = unsafe { libc::sysconf(libc::_SC_PAGESIZE) };
        DeviceCaps {
            platform: platform(),
            host_arch: arch(),
            page_size: if size > 0 { size as u64 } else { 4096 },
            available_components: AvailableComponents {
                cnc_ddraw: has("ddraw.dll") || has("cnc-ddraw/ddraw.dll"),
                dxvk_x86: dxvk("x32"),
                dxvk_x86_native,
                dxvk_x64: dxvk("x64"),
                dxvk_arm64ec: dxvk("arm64ec"),
                wine_vulkan,
                opengl_native,
                mesa_zink,
                fex_wow64: has("fex/libwow64fex.dll"),
                fex_arm64ec: has("fex/libarm64ecfex.dll"),
                ..Default::default()
            },
            system_fonts: fonts(),
            ..Default::default()
        }
    }
}

fn platform() -> Platform {
    if cfg!(target_os = "macos") {
        Platform::Macos
    } else {
        Platform::Linux
    }
}
fn arch() -> HostArch {
    if cfg!(target_arch = "aarch64") {
        HostArch::Aarch64
    } else {
        HostArch::X86_64
    }
}

fn fonts() -> Vec<SystemFontInfo> {
    let (mut dirs, user) = if cfg!(target_os = "macos") {
        (
            vec![
                PathBuf::from("/System/Library/Fonts"),
                "/Library/Fonts".into(),
            ],
            "Library/Fonts",
        )
    } else {
        (
            vec![PathBuf::from("/usr/share/fonts")],
            ".local/share/fonts",
        )
    };
    if let Some(home) = env::var_os("HOME") {
        dirs.push(Path::new(&home).join(user));
    }
    let mut found = Vec::new();
    while let Some(dir) = dirs.pop() {
        let Ok(entries) = fs::read_dir(dir) else {
            continue;
        };
        for entry in entries.flatten() {
            let Ok(ty) = entry.file_type() else { continue };
            let p = entry.path();
            if ty.is_dir() {
                dirs.push(p);
                continue;
            }
            let file_name = entry.file_name().to_string_lossy().into_owned();
            let lower = file_name.to_lowercase();
            if ![".otf", ".ttf", ".ttc"]
                .iter()
                .any(|ext| lower.ends_with(ext))
                || !p.is_file()
            {
                continue;
            }
            let cjk = [
                "cjk",
                "pingfang",
                "hiragino",
                "ヒラギノ",
                "heiti",
                "songti",
                "simsun",
                "wenquanyi",
                "wqy",
                "droidsansfallback",
                "sourcehan",
            ]
            .iter()
            .any(|s| lower.contains(s));
            let latin = [
                "arial.ttf",
                "dejavusans.ttf",
                "liberationsans-regular.ttf",
                "roboto-regular.ttf",
                "notosans-regular.ttf",
                "helvetica.ttc",
            ]
            .contains(&lower.as_str());
            if cjk || latin {
                found.push(SystemFontInfo {
                    path: p.to_string_lossy().into_owned(),
                    file_name,
                    families: font_families(&p).unwrap_or_default(),
                    is_latin_fallback: latin,
                });
            }
        }
    }
    found.sort_by_key(|font| {
        (
            !font.file_name.to_lowercase().contains("regular"),
            font.path.clone(),
        )
    });
    found
}

// Read only the sfnt directory and Unicode family-name records. Font collections
// use absolute table offsets, even when the face directory starts mid-file.
fn font_families(path: &Path) -> std::io::Result<Vec<String>> {
    use std::os::unix::fs::FileExt;
    let file = fs::File::open(path)?;
    let word = |offset| -> std::io::Result<u16> {
        let mut bytes = [0; 2];
        file.read_exact_at(&mut bytes, offset)?;
        Ok(u16::from_be_bytes(bytes))
    };
    let dword = |offset| -> std::io::Result<u32> {
        let mut bytes = [0; 4];
        file.read_exact_at(&mut bytes, offset)?;
        Ok(u32::from_be_bytes(bytes))
    };
    let faces = if dword(0)? == u32::from_be_bytes(*b"ttcf") {
        (0..dword(8)?.min(64))
            .map(|i| dword(12 + 4 * u64::from(i)))
            .collect::<std::io::Result<Vec<_>>>()?
    } else {
        vec![0]
    };
    let mut families = Vec::new();
    for face in faces {
        let face = u64::from(face);
        for i in 0..word(face + 4)?.min(512) {
            let table_record = face + 12 + 16 * u64::from(i);
            if dword(table_record)? != u32::from_be_bytes(*b"name") {
                continue;
            }
            let table = u64::from(dword(table_record + 8)?);
            let storage = table + u64::from(word(table + 4)?);
            let mut family = None;
            for j in 0..word(table + 2)?.min(4096) {
                let record = table + 6 + 12 * u64::from(j);
                let platform = word(record)?;
                let length = word(record + 8)?;
                if !matches!(platform, 0 | 3)
                    || word(record + 6)? != 1
                    || !(2..=512).contains(&length)
                    || length % 2 != 0
                {
                    continue;
                }
                let mut bytes = vec![0; usize::from(length)];
                file.read_exact_at(&mut bytes, storage + u64::from(word(record + 10)?))?;
                let units = bytes
                    .chunks_exact(2)
                    .map(|pair| u16::from_be_bytes([pair[0], pair[1]]))
                    .collect::<Vec<_>>();
                let Ok(name) = String::from_utf16(&units) else {
                    continue;
                };
                if name.trim().is_empty() || name.chars().any(char::is_control) {
                    continue;
                }
                if platform == 3 && word(record + 4)? == 0x409 {
                    family = Some(name);
                    break;
                }
                family.get_or_insert(name);
            }
            if let Some(name) = family
                && !families.contains(&name)
            {
                families.push(name);
            }
            break;
        }
    }
    Ok(families)
}

/// Plugin identification and Wine availability, serialized by the info command.
#[derive(Debug, Serialize)]
pub struct DesktopBackendInfo {
    /// Stable backend identifier.
    pub backend_id: &'static str,
    /// User-facing name.
    pub display_name: &'static str,
    /// Package version.
    pub version: &'static str,
    /// Desktop manager protocol version.
    pub protocol_version: u32,
    /// Native operating system.
    pub platform: Platform,
    /// Native CPU architecture.
    pub host_arch: HostArch,
    /// Resolved Wine loader.
    pub wine_binary: Option<PathBuf>,
    /// Resolved Wine server.
    pub wineserver_binary: Option<PathBuf>,
    /// Wine's version string when available.
    pub wine_version: Option<String>,
    /// Whether both required executables are present.
    pub ready: bool,
    /// Required executables missing from this installation.
    pub missing_components: Vec<&'static str>,
    /// PE architectures supported by the planner.
    pub supported_guest_archs: [&'static str; 2],
}
