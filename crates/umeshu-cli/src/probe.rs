//! Locate the bundled macOS runtime and collect planner capabilities.

use serde::Serialize;
use std::{
    collections::BTreeMap,
    env, fs,
    os::unix::fs::PermissionsExt,
    path::{Path, PathBuf},
    process::{Command, Stdio},
};
use umeshu_launch::{AvailableComponents, DeviceCaps, HostArch, Platform, SystemFontInfo};

pub(crate) const DXMT_UNIX: &[&str] = &[
    "dxmt/dxmt_native.so",
    "dxmt/libwine_dxmt_native.dylib",
    "libwine_dxmt_native.dylib",
    "wine/lib/wine/aarch64-unix/dxmt_native.so",
];
pub(crate) const DXMT_BRIDGE: &[&str] = &[
    "dxmt/x32-native/dxmt_native.dll",
    "wine/lib/wine/i386-windows/dxmt_native.dll",
];

/// Tool and component locations resolved once for a desktop request.
#[derive(Debug, Clone)]
pub struct Runtime {
    /// Executable Wine loader, when available.
    pub wine: Option<PathBuf>,
    /// Executable wineserver, when available.
    pub wineserver: Option<PathBuf>,
    /// Root of the bundled Wine and component tree.
    pub runtime_dir: Option<PathBuf>,
}

fn executable(path: &Path) -> bool {
    fs::metadata(path).is_ok_and(|m| m.is_file() && m.permissions().mode() & 0o111 != 0)
}

fn configured(explicit: Option<&Path>, vars: &[&str]) -> Option<PathBuf> {
    explicit.map(Path::to_owned).or_else(|| {
        vars.iter().find_map(|key| {
            env::var_os(key)
                .filter(|value| !value.is_empty())
                .map(PathBuf::from)
        })
    })
}

fn bundled_runtime() -> Option<PathBuf> {
    let exe = env::current_exe().ok()?;
    let dir = exe.parent()?;
    dir.parent()
        .into_iter()
        .chain([dir])
        .map(|base| base.join("runtime"))
        .find(|path| path.is_dir())
}

fn locate(configured: Option<PathBuf>, dir: Option<&Path>, names: &[&str]) -> Option<PathBuf> {
    match configured {
        Some(path) => std::path::absolute(path).ok().filter(|p| executable(p)),
        None => {
            let dir = dir?;
            names
                .iter()
                .map(|name| dir.join(name))
                .find(|p| executable(p))
        }
    }
}

impl Runtime {
    /// Discover Wine and staged assets. Explicit and environment selections are authoritative.
    pub fn discover(
        wine: Option<&Path>,
        server: Option<&Path>,
        runtime_dir: Option<&Path>,
    ) -> Self {
        let runtime_dir = configured(runtime_dir, &["UMESHU_RUNTIME_DIR"])
            .or_else(bundled_runtime)
            .and_then(|path| std::path::absolute(path).ok());
        let bin = runtime_dir.as_ref().map(|root| root.join("wine/bin"));
        let wine = locate(
            configured(wine, &["UMESHU_WINE", "WINELOADER"]),
            bin.as_deref(),
            &["wine", "wine64"],
        );
        let wineserver = locate(
            configured(server, &["WINESERVER"]),
            bin.as_deref().or_else(|| wine.as_deref()?.parent()),
            &["wineserver"],
        );
        Self {
            wine,
            wineserver,
            runtime_dir,
        }
    }

    /// Select the layout supported by the selected Wine loader, including
    /// older isolated development builds. Provisioned loaders use fixed addresses.
    pub(crate) fn apply_macos_guest_env(&self, env: &mut BTreeMap<String, String>) {
        const CONTENTS: &str = "lib/wine/aarch64-unix/wine.app/Contents";
        let root = match self.wine.as_deref() {
            Some(binary) => {
                let loader = Path::new(CONTENTS).join("MacOS/wine");
                let Some(relative) = [Path::new("bin/wine"), Path::new("bin/wine64"), &loader]
                    .into_iter()
                    .find(|candidate| binary.ends_with(candidate))
                else {
                    return;
                };
                binary
                    .ancestors()
                    .nth(relative.components().count())
                    .map(Path::to_owned)
            }
            None => self.runtime_dir.as_ref().map(|dir| dir.join("wine")),
        };
        let Some(root) = root else { return };
        let app = root.join(CONTENTS);
        if (root.join(".umeshu-guest-relocated").is_file()
            || root.join(".umeshu-guest-experimental").is_file())
            && executable(&app.join("MacOS/wine"))
            && !app.join("embedded.provisionprofile").exists()
        {
            env.entry("UMESHU_SHARED_DATA_MODE".into())
                .or_insert_with(|| "relocated".into());
            env.entry("UMESHU_GUEST32_MODE".into())
                .or_insert_with(|| "window".into());
        }
    }

    /// Query plugin metadata. Only this operation invokes Wine for its version.
    pub fn info(&self) -> DesktopBackendInfo {
        let mut missing_components = [("wine", &self.wine), ("wineserver", &self.wineserver)]
            .into_iter()
            .filter_map(|(name, path)| path.is_none().then_some(name))
            .collect::<Vec<_>>();
        // Standalone tool overrides have no bundled PE module tree to inspect.
        if let Some(root) = &self.runtime_dir {
            let modules = root.join("wine/lib/wine");
            if modules.is_dir() {
                for arch in ["aarch64-windows", "i386-windows"] {
                    let dir = modules.join(arch);
                    if [
                        "ntdll.dll",
                        "kernel32.dll",
                        "evr.dll",
                        "dxva2.dll",
                        "winegstreamer.dll",
                    ]
                    .iter()
                    .any(|file| {
                        !fs::metadata(dir.join(file)).is_ok_and(|m| m.is_file() && m.len() > 0)
                    }) {
                        missing_components.push(arch);
                    }
                }
            }
        }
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
        let hybrid = |backend: &str, dll: &str| {
            self.runtime_dir.as_ref().is_some_and(|dir| {
                umeshu_profile::is_arm64ec_dll(&dir.join(backend).join("arm64ec").join(dll))
            })
        };
        let dxvk = |arch: &str| {
            ["d3d9", "d3d11", "dxgi"]
                .iter()
                .all(|dll| has(&format!("dxvk/{arch}/{dll}.dll")))
        };
        let native_unix =
            has("libwine_dxvk_native.so") || has("wine/lib/wine/aarch64-unix/dxvk_native.so");
        let dxvk_x86_native = ["d3d11", "dxgi"]
            .iter()
            .all(|dll| has(&format!("dxvk/x32-native/{dll}.dll")))
            && native_unix;
        let native_proxy = |name: &str| {
            has("wine/lib/wine/i386-windows/dxvk_native.dll")
                && native_unix
                && has(&format!("dxvk/x32-native/{name}.dll"))
                && has(&format!("libdxvk_{name}.so"))
        };
        // Presence of the bridge alone says nothing about the DXMT implementation.
        // Match the loader's dependency directory and reject truncated staging files.
        let dxmt_file = |name: &str| {
            self.runtime_dir.as_ref().is_some_and(|r| {
                fs::metadata(r.join(name)).is_ok_and(|m| m.is_file() && m.len() > 0)
            })
        };
        let dxmt_pe = |arch: &str| {
            umeshu_launch::graphics::dxmt::required_pe_dlls()
                .all(|dll| dxmt_file(&format!("dxmt/{arch}/{dll}")))
        };
        // Earlier bundles embed AIR conversion in both WineMetal images.
        // A split bundle needs the shared compiler even for its x86 bridge.
        let requires_airconv = self
            .runtime_dir
            .as_deref()
            .and_then(Path::parent)
            .and_then(|root| fs::read(root.join("manifest.json")).ok())
            .and_then(|data| serde_json::from_slice::<serde_json::Value>(&data).ok())
            .is_some_and(|manifest| {
                manifest["components"]
                    .as_array()
                    .is_some_and(|items| items.iter().any(|item| item == "dxmt-airconv"))
            });
        let compiler_ready = !requires_airconv || dxmt_file("dxmt/libdxmt_airconv.dylib");
        let dxmt_winemetal = compiler_ready && dxmt_file("dxmt/winemetal.so");
        let dxmt = |arch: &str| {
            dxmt_winemetal && dxmt_file(&format!("dxmt/{arch}/winemetal.dll")) && dxmt_pe(arch)
        };
        let dxmt_native = compiler_ready
            && DXMT_UNIX.iter().any(|path| dxmt_file(path))
            && DXMT_BRIDGE.iter().any(|path| dxmt_file(path))
            && dxmt_pe("x32-native")
            && ["winemetal", "dxgi", "d3d11", "d3d10core", "d3d9", "d3d8"]
                .iter()
                .all(|name| dxmt_file(&format!("dxmt/{name}.dylib")));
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
                dxvk_x86_native_d3d8: Some(native_proxy("d3d8")),
                dxvk_x86_native_d3d9: Some(native_proxy("d3d9")),
                dxvk_x64: dxvk("x64"),
                dxvk_arm64ec: dxvk("arm64ec")
                    && umeshu_launch::graphics::required_pe_dlls().all(|dll| {
                        !has(&format!("dxvk/arm64ec/{dll}")) || hybrid("dxvk", dll)
                    }),
                dxmt_x86: dxmt("x32"),
                dxmt_x86_native: dxmt_native,
                dxmt_x86_native_d3d8: Some(dxmt_native),
                dxmt_x86_native_d3d9: Some(dxmt_native),
                dxmt_x64: dxmt("x64"),
                dxmt_arm64ec: dxmt_winemetal
                    && hybrid("dxmt", "winemetal.dll")
                    && umeshu_launch::graphics::required_pe_dlls().all(|dll| hybrid("dxmt", dll)),
                dxmt_winemetal,
                moltenvk: has("moltenvk/MoltenVK_icd.json") && has("moltenvk/libMoltenVK.dylib"),
                display_vk_layer: has("display/umeshu_display_layer.json")
                    && has("display/libumeshu_display_vk_layer.dylib"),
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
    Platform::Macos
}

fn arch() -> HostArch {
    if cfg!(target_arch = "aarch64") {
        HostArch::Aarch64
    } else {
        HostArch::X86_64
    }
}

fn fonts() -> Vec<SystemFontInfo> {
    let mut dirs = vec![
        PathBuf::from("/System/Library/Fonts"),
        "/Library/Fonts".into(),
    ];
    if let Some(home) = env::var_os("HOME") {
        dirs.push(Path::new(&home).join("Library/Fonts"));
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
                    families: umeshu_font::read_font_families(&p).unwrap_or_default(),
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
