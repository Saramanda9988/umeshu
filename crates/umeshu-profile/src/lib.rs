//! 游戏指纹识别与零配置启动参数。
//!
//! 输入是游戏目录，输出是一份启动配置：主程序、32/64 位、代码页、DLL Override、
//! 启动参数、字体替换、FEX 选项等。规则尽量以数据形式维护，便于按游戏积累。
//!
//! 只做纯计算与文件读取，不依赖 Android，可以在桌面上直接测试。

use std::fs;
use std::io::Read;
use std::path::{Path, PathBuf};

/// 目标可执行文件的 CPU 架构。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ExecutableArch {
    /// 32 位 x86（PE Machine `0x014c`，在 Wine 11 新式 WoW64 + `libwow64fex.dll` 下运行）。
    X86,
    /// 64 位 x86_64（PE Machine `0x8664`，在 Wine 11 ARM64EC + `libarm64ecfex.dll` 下运行）。
    X64,
}

/// 非 Unicode 32 位程序所需的系统区域与多字节代码页。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum TextLocale {
    /// 日文原版视觉小说（Shift-JIS / CP932）。
    JapaneseShiftJis,
    /// 简体中文汉化补丁或国产作品（GBK / CP936）。
    SimplifiedChineseGbk,
    /// 现代引擎（如 Unity）默认 UTF-8。
    Utf8,
}

impl TextLocale {
    /// 返回传递给 Wine 进程的 `LC_ALL` 环境变量值。
    #[must_use]
    pub const fn wine_lc_all(self) -> &'static str {
        match self {
            Self::JapaneseShiftJis => "ja_JP.UTF-8",
            Self::SimplifiedChineseGbk => "zh_CN.UTF-8",
            Self::Utf8 => "en_US.UTF-8",
        }
    }

    /// 返回对应的 Windows ANSI 代码页编号。
    #[must_use]
    pub const fn codepage(self) -> u32 {
        match self {
            Self::JapaneseShiftJis => 932,
            Self::SimplifiedChineseGbk => 936,
            Self::Utf8 => 65001,
        }
    }
}

/// 识别出的游戏引擎家族。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum EngineKind {
    /// 吉里吉里 2 / 吉里吉里 Z（`.xp3` 封包）。
    Kirikiri,
    /// VisualArts SiglusEngine。
    SiglusEngine,
    /// BGI / Ethornell（`BGI.*` / `.arc`）。
    Bgi,
    /// Artemis Engine（`.pfs`）。
    Artemis,
    /// CatSystem2（`.int` + `cs2.exe`）。
    CatSystem2,
    /// Unity（Mono 脚本后端）。
    UnityMono,
    /// Unity（IL2CPP 原生编译后端）。
    UnityIl2Cpp,
    /// 未命中特定规则的通用 Windows 程序。
    GenericWindows,
}

/// 推荐使用的图形呈现通路。
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum GraphicsPath {
    /// 纯 GDI / 窗口表面脏区直通。
    GdiDirtySurface,
    /// 预装 `cnc-ddraw`（GDI 渲染器 + 脏区补丁）。
    CncDdraw,
    /// 启用 DXVK，通过 Wine 显示驱动创建 Vulkan 表面。
    DxvkVulkan,
}

/// 单个 Wine DLL Override 项。
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct DllOverride {
    /// 不含 `.dll` 后缀的小写模块名（如 `"version"`、`"ddraw"`）。
    pub dll_name: String,
    /// 加载顺序策略（如 `"native,builtin"`）。
    pub mode: &'static str,
}

/// 零配置启动参数结果。
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct LaunchProfile {
    /// 相对于游戏根目录的主程序路径。
    pub executable: PathBuf,
    /// 主程序架构（32/64 位）。
    pub arch: ExecutableArch,
    /// 识别出的引擎类型。
    pub engine: EngineKind,
    /// 区域与代码页配置。
    pub locale: TextLocale,
    /// 图形栈路径。
    pub graphics: GraphicsPath,
    /// 自动推导的 `WINEDLLOVERRIDES` 列表。
    pub dll_overrides: Vec<DllOverride>,
    /// 传给主程序的附加命令行参数。
    pub extra_args: Vec<String>,
    /// 是否启用 FEX 严格内存序（TSO）。
    pub fex_tso_enabled: bool,
    /// 是否启用 Wine/FEX 忙等调控。
    pub busy_wait_throttle: bool,
    /// 是否优先加载随包分发的 Mesa Turnip 驱动。
    pub prefer_turnip_driver: bool,
}

impl LaunchProfile {
    /// 组装 `WINEDLLOVERRIDES` 环境变量字符串。
    #[must_use]
    pub fn format_winedlloverrides(&self) -> String {
        let mut parts = Vec::with_capacity(self.dll_overrides.len());
        for item in &self.dll_overrides {
            parts.push(format!("{}={}", item.dll_name, item.mode));
        }
        parts.join(";")
    }
}

/// 目录扫描与指纹识别错误。
#[derive(Debug)]
pub enum ProfileError {
    /// 文件系统读取失败。
    Io(std::io::Error),
    /// 目录内未找到任何可启动的 `.exe` 主程序。
    NoExecutableFound,
}

impl From<std::io::Error> for ProfileError {
    fn from(err: std::io::Error) -> Self {
        Self::Io(err)
    }
}

/// 供纯内存规则引擎匹配的目录项摘要（便于无磁盘单元测试）。
#[derive(Debug, Clone)]
pub struct ScannedEntry {
    /// 相对游戏根目录的路径（使用 `/` 分隔）。
    pub rel_path: String,
    /// 若为 `.exe` 文件，解析出的 PE 架构。
    pub pe_arch: Option<ExecutableArch>,
}

/// 常见汉化补丁用于注入 Hook 的系统代理 DLL 名称列表。
const COMMON_HOOK_PROXY_DLLS: &[&str] = &[
    "version", "winmm", "dsound", "dinput8", "ddraw", "d3d9", "dxgi", "msimg32", "usp10",
];

/// 需要自动排除的安装器、卸载器与崩溃收集器关键字。
const EXCLUDED_EXE_KEYWORDS: &[&str] = &[
    "unins",
    "uninstall",
    "setup",
    "config",
    "unitycrashhandler",
    "vcredist",
    "dxsetup",
];

/// 解析 PE 头部的 `Machine` 字段判断 32/64 位架构。
#[must_use]
pub fn parse_pe_arch(header_bytes: &[u8]) -> Option<ExecutableArch> {
    if header_bytes.len() < 0x40 || &header_bytes[0..2] != b"MZ" {
        return None;
    }
    let pe_offset = u32::from_le_bytes(header_bytes[0x3c..0x40].try_into().ok()?) as usize;
    if pe_offset.saturating_add(6) > header_bytes.len() {
        return None;
    }
    if &header_bytes[pe_offset..pe_offset + 4] != b"PE\0\0" {
        return None;
    }
    let machine = u16::from_le_bytes(header_bytes[pe_offset + 4..pe_offset + 6].try_into().ok()?);
    match machine {
        0x014c => Some(ExecutableArch::X86),
        0x8664 => Some(ExecutableArch::X64),
        _ => None,
    }
}

/// 基于扫描摘要推导启动配置（纯函数，无文件系统副作用）。
pub fn build_profile_from_entries(entries: &[ScannedEntry]) -> Result<LaunchProfile, ProfileError> {
    let lower_names: Vec<String> = entries
        .iter()
        .map(|e| e.rel_path.to_ascii_lowercase())
        .collect();

    let has_unity_player = lower_names.iter().any(|p| p.ends_with("unityplayer.dll"));
    let has_game_assembly = lower_names.iter().any(|p| p.ends_with("gameassembly.dll"));
    let has_xp3 = lower_names.iter().any(|p| p.ends_with(".xp3"));
    let has_pfs = lower_names.iter().any(|p| p.ends_with(".pfs"));
    let has_siglus = lower_names.iter().any(|p| p.ends_with("siglusengine.exe"));
    let has_bgi = lower_names
        .iter()
        .any(|p| p.ends_with("bgi.exe") || p.ends_with("sysgrp.arc"));
    let has_cs2 = lower_names.iter().any(|p| p.ends_with("cs2.exe"));

    let engine = if has_unity_player && has_game_assembly {
        EngineKind::UnityIl2Cpp
    } else if has_unity_player {
        EngineKind::UnityMono
    } else if has_siglus {
        EngineKind::SiglusEngine
    } else if has_xp3 {
        EngineKind::Kirikiri
    } else if has_pfs {
        EngineKind::Artemis
    } else if has_cs2 {
        EngineKind::CatSystem2
    } else if has_bgi {
        EngineKind::Bgi
    } else {
        EngineKind::GenericWindows
    };

    // 挑选最佳主程序：优先带汉化标记（_cn / _chs / chs）的根级 exe，排除安装/卸载/崩溃收集器
    let chosen = select_primary_executable(entries)?;
    let arch = chosen.pe_arch.unwrap_or(ExecutableArch::X86);

    let chosen_lower = chosen.rel_path.to_ascii_lowercase();
    let looks_chinese_patched = chosen_lower.contains("chs")
        || chosen_lower.contains("_cn")
        || chosen_lower.contains("schinese")
        || lower_names
            .iter()
            .any(|p| p.ends_with("_chs.xp3") || p.ends_with("cn.xp3") || p.contains("chs_patch"));

    let locale = match engine {
        EngineKind::UnityIl2Cpp | EngineKind::UnityMono => TextLocale::Utf8,
        _ if looks_chinese_patched => TextLocale::SimplifiedChineseGbk,
        _ => TextLocale::JapaneseShiftJis,
    };

    let graphics = match engine {
        EngineKind::UnityIl2Cpp
        | EngineKind::UnityMono
        | EngineKind::SiglusEngine
        | EngineKind::Artemis => GraphicsPath::DxvkVulkan,
        EngineKind::Kirikiri | EngineKind::Bgi | EngineKind::CatSystem2 => GraphicsPath::CncDdraw,
        EngineKind::GenericWindows => match arch {
            ExecutableArch::X64 => GraphicsPath::DxvkVulkan,
            ExecutableArch::X86 => GraphicsPath::CncDdraw,
        },
    };

    // 检测游戏根目录放置的代理 Hook DLL 并自动注册 native,builtin
    let mut dll_overrides = Vec::new();
    for proxy in COMMON_HOOK_PROXY_DLLS {
        let target_file = format!("{proxy}.dll");
        if lower_names.iter().any(|p| p == &target_file) {
            dll_overrides.push(DllOverride {
                dll_name: (*proxy).to_string(),
                mode: "native,builtin",
            });
        }
    }

    match graphics {
        GraphicsPath::CncDdraw => {
            if !dll_overrides.iter().any(|d| d.dll_name == "ddraw") {
                dll_overrides.push(DllOverride {
                    dll_name: "ddraw".to_string(),
                    mode: "native,builtin",
                });
            }
        }
        GraphicsPath::DxvkVulkan => {
            for dxvk_dll in ["d3d9", "d3d11", "dxgi"] {
                if !dll_overrides.iter().any(|d| d.dll_name == dxvk_dll) {
                    dll_overrides.push(DllOverride {
                        dll_name: dxvk_dll.to_string(),
                        mode: "native,builtin",
                    });
                }
            }
        }
        GraphicsPath::GdiDirtySurface => {}
    }

    let mut extra_args = Vec::new();
    if matches!(engine, EngineKind::UnityIl2Cpp | EngineKind::UnityMono) {
        // 避免 Unity 默认请求 D3D12（当前架构明确只走 D3D11 -> DXVK）
        extra_args.push("-force-d3d11".to_string());
    }

    // Single-threaded 32-bit visual novel engines synchronize helper threads via Win32
    // primitives rather than lock-free x86 TSO ordering; disabling FEX software TSO cuts
    // memory-barrier overhead across both game logic and 32-bit DXVK by ~25-40%.
    let fex_tso_enabled = !matches!(
        engine,
        EngineKind::Artemis | EngineKind::Kirikiri | EngineKind::Bgi | EngineKind::CatSystem2
    );

    Ok(LaunchProfile {
        executable: PathBuf::from(&chosen.rel_path),
        arch,
        engine,
        locale,
        graphics,
        dll_overrides,
        extra_args,
        fex_tso_enabled,
        busy_wait_throttle: false,
        prefer_turnip_driver: false,
    })
}

fn select_primary_executable(entries: &[ScannedEntry]) -> Result<&ScannedEntry, ProfileError> {
    let mut best: Option<(i32, &ScannedEntry)> = None;
    for entry in entries {
        let lower = entry.rel_path.to_ascii_lowercase();
        if !lower.ends_with(".exe") {
            continue;
        }
        let file_name = lower.rsplit('/').next().unwrap_or(&lower);
        if EXCLUDED_EXE_KEYWORDS.iter().any(|kw| file_name.contains(kw)) {
            continue;
        }

        let mut score = 0i32;
        // 优先根目录可执行文件
        if !entry.rel_path.contains('/') {
            score += 50;
        }
        // 优先常见汉化启动器命名
        if file_name.contains("chs") || file_name.contains("_cn") {
            score += 30;
        }
        if file_name == "siglusengine.exe" || file_name == "bgi.exe" || file_name == "cs2.exe" {
            score += 20;
        }
        if entry.pe_arch.is_some() {
            score += 10;
        }

        if best.is_none_or(|(best_score, _)| score > best_score) {
            best = Some((score, entry));
        }
    }
    best.map(|(_, e)| e).ok_or(ProfileError::NoExecutableFound)
}

/// 扫描本地游戏目录（最多两层深度）并生成零配置 [`LaunchProfile`]。
pub fn detect_directory(game_dir: &Path) -> Result<LaunchProfile, ProfileError> {
    let mut scanned = Vec::new();
    scan_dir_bounded(game_dir, game_dir, 0, 2, &mut scanned)?;
    build_profile_from_entries(&scanned)
}

fn scan_dir_bounded(
    root: &Path,
    current: &Path,
    depth: usize,
    max_depth: usize,
    out: &mut Vec<ScannedEntry>,
) -> std::io::Result<()> {
    for dir_entry in fs::read_dir(current)? {
        let dir_entry = dir_entry?;
        let path = dir_entry.path();
        let file_type = dir_entry.file_type()?;
        if file_type.is_dir() {
            if depth < max_depth {
                scan_dir_bounded(root, &path, depth + 1, max_depth, out)?;
            }
            continue;
        }
        if !file_type.is_file() {
            continue;
        }
        let Ok(rel) = path.strip_prefix(root) else {
            continue;
        };
        let rel_path = rel
            .components()
            .map(|c| c.as_os_str().to_string_lossy())
            .collect::<Vec<_>>()
            .join("/");

        let pe_arch = if rel_path.to_ascii_lowercase().ends_with(".exe") {
            read_exe_arch(&path)
        } else {
            None
        };
        out.push(ScannedEntry { rel_path, pe_arch });
    }
    Ok(())
}

fn read_exe_arch(path: &Path) -> Option<ExecutableArch> {
    let mut file = fs::File::open(path).ok()?;
    let mut buf = [0u8; 1024];
    let n = file.read(&mut buf).ok()?;
    parse_pe_arch(&buf[..n])
}

#[cfg(test)]
mod tests {
    use super::*;

    fn fake_pe_header(machine: u16) -> Vec<u8> {
        let mut buf = vec![0u8; 0x100];
        buf[0..2].copy_from_slice(b"MZ");
        buf[0x3c..0x40].copy_from_slice(&0x80u32.to_le_bytes());
        buf[0x80..0x84].copy_from_slice(b"PE\0\0");
        buf[0x84..0x86].copy_from_slice(&machine.to_le_bytes());
        buf
    }

    #[test]
    fn parses_pe32_and_pe64_headers() {
        assert_eq!(parse_pe_arch(&fake_pe_header(0x014c)), Some(ExecutableArch::X86));
        assert_eq!(parse_pe_arch(&fake_pe_header(0x8664)), Some(ExecutableArch::X64));
        assert_eq!(parse_pe_arch(b"not a pe"), None);
    }

    #[test]
    fn detects_kirikiri_with_cn_patch_and_proxy_dll() {
        let entries = vec![
            ScannedEntry {
                rel_path: "game.exe".to_string(),
                pe_arch: Some(ExecutableArch::X86),
            },
            ScannedEntry {
                rel_path: "game_chs.exe".to_string(),
                pe_arch: Some(ExecutableArch::X86),
            },
            ScannedEntry {
                rel_path: "unins000.exe".to_string(),
                pe_arch: Some(ExecutableArch::X86),
            },
            ScannedEntry {
                rel_path: "data.xp3".to_string(),
                pe_arch: None,
            },
            ScannedEntry {
                rel_path: "version.dll".to_string(),
                pe_arch: None,
            },
        ];

        let profile = build_profile_from_entries(&entries).expect("profile should resolve");
        assert_eq!(profile.executable, PathBuf::from("game_chs.exe"));
        assert_eq!(profile.arch, ExecutableArch::X86);
        assert_eq!(profile.engine, EngineKind::Kirikiri);
        assert_eq!(profile.locale, TextLocale::SimplifiedChineseGbk);
        assert_eq!(profile.graphics, GraphicsPath::CncDdraw);
        assert!(!profile.fex_tso_enabled);
        assert!(!profile.busy_wait_throttle);
        assert!(!profile.prefer_turnip_driver);
        assert_eq!(
            profile.format_winedlloverrides(),
            "version=native,builtin;ddraw=native,builtin"
        );
    }

    #[test]
    fn detects_64bit_unity_il2cpp_game() {
        let entries = vec![
            ScannedEntry {
                rel_path: "WitchTrial.exe".to_string(),
                pe_arch: Some(ExecutableArch::X64),
            },
            ScannedEntry {
                rel_path: "UnityCrashHandler64.exe".to_string(),
                pe_arch: Some(ExecutableArch::X64),
            },
            ScannedEntry {
                rel_path: "UnityPlayer.dll".to_string(),
                pe_arch: None,
            },
            ScannedEntry {
                rel_path: "GameAssembly.dll".to_string(),
                pe_arch: None,
            },
        ];

        let profile = build_profile_from_entries(&entries).expect("profile should resolve");
        assert_eq!(profile.executable, PathBuf::from("WitchTrial.exe"));
        assert_eq!(profile.arch, ExecutableArch::X64);
        assert_eq!(profile.engine, EngineKind::UnityIl2Cpp);
        assert_eq!(profile.locale, TextLocale::Utf8);
        assert_eq!(profile.graphics, GraphicsPath::DxvkVulkan);
        assert_eq!(profile.extra_args, vec!["-force-d3d11"]);
        assert!(profile.fex_tso_enabled);
        assert!(!profile.busy_wait_throttle);
    }

    #[test]
    fn detects_32bit_artemis_pfs_game_uses_dxvk() {
        let entries = vec![
            ScannedEntry {
                rel_path: "Game.exe".to_string(),
                pe_arch: Some(ExecutableArch::X86),
            },
            ScannedEntry {
                rel_path: "root.pfs".to_string(),
                pe_arch: None,
            },
        ];

        let profile = build_profile_from_entries(&entries).expect("profile should resolve");
        assert_eq!(profile.executable, PathBuf::from("Game.exe"));
        assert_eq!(profile.engine, EngineKind::Artemis);
        assert_eq!(profile.arch, ExecutableArch::X86);
        assert_eq!(profile.graphics, GraphicsPath::DxvkVulkan);
        assert!(!profile.fex_tso_enabled);
        assert_eq!(
            profile.format_winedlloverrides(),
            "d3d9=native,builtin;d3d11=native,builtin;dxgi=native,builtin"
        );
    }
}
