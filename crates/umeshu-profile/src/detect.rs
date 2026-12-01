//! PE 头部解析、目录扫描与游戏指纹识别逻辑。

use crate::types::{
    BundledConfigs, EngineKind, ExecutableArch, ExecutableCandidate, GameFacts, GraphicsPath,
    PROFILE_SCHEMA_VERSION, ProfileError, ScannedEntry, TextLocale,
};
use std::fs;
use std::io::Read;
use std::path::Path;

/// 常见汉化补丁用于注入 Hook 的系统代理 DLL 名称列表。
pub(crate) const COMMON_HOOK_PROXY_DLLS: &[&str] = &[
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

/// 游戏目录随包字体扩展名。
const FONT_EXTENSIONS: &[&str] = &[".ttf", ".otf", ".ttc"];

/// 常见光盘镜像文件扩展名。
const DISC_IMAGE_EXTENSIONS: &[&str] = &[".iso", ".cue", ".mdf", ".mds", ".img"];

/// 自动读取根目录 `ddraw.ini` 的最大字节数（64 KiB）。
const MAX_DDRAW_INI_BYTES: u64 = 64 * 1024;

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

/// 根据引擎与可执行文件位数返回默认推荐的图形通路。
pub(crate) const fn recommended_graphics_for(
    engine: EngineKind,
    arch: ExecutableArch,
) -> GraphicsPath {
    match engine {
        EngineKind::UnityIl2Cpp
        | EngineKind::UnityMono
        | EngineKind::SiglusEngine
        | EngineKind::Artemis => GraphicsPath::DxvkVulkan,
        EngineKind::Kirikiri | EngineKind::Bgi | EngineKind::CatSystem2 => GraphicsPath::CncDdraw,
        EngineKind::GenericWindows => match arch {
            ExecutableArch::X64 => GraphicsPath::DxvkVulkan,
            ExecutableArch::X86 => GraphicsPath::CncDdraw,
        },
    }
}

/// 基于扫描摘要推导只读游戏事实 [`GameFacts`]（纯函数，无文件系统副作用）。
pub fn build_facts_from_entries(entries: &[ScannedEntry]) -> Result<GameFacts, ProfileError> {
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

    let executables = rank_executables(entries)?;
    let primary = &executables[0];
    let primary_executable = primary.rel_path.clone();
    let arch = primary.arch.unwrap_or(ExecutableArch::X86);

    let detected_locale = detect_locale(engine, &primary_executable, &lower_names);
    let recommended_graphics = recommended_graphics_for(engine, arch);

    // 仅记录游戏根目录实际存在的代理 Hook DLL，不混入图形后端 DLL。
    let mut proxy_dlls = Vec::new();
    for proxy in COMMON_HOOK_PROXY_DLLS {
        let target_file = format!("{proxy}.dll");
        if lower_names.iter().any(|p| p == &target_file) {
            proxy_dlls.push((*proxy).to_string());
        }
    }

    let mut bundled_fonts: Vec<String> = entries
        .iter()
        .filter(|e| {
            let lower = e.rel_path.to_ascii_lowercase();
            FONT_EXTENSIONS.iter().any(|ext| lower.ends_with(ext))
        })
        .map(|e| e.rel_path.clone())
        .collect();
    bundled_fonts.sort_by(|a, b| {
        a.matches('/')
            .count()
            .cmp(&b.matches('/').count())
            .then_with(|| a.cmp(b))
    });
    bundled_fonts.dedup();

    let bundled_configs = BundledConfigs {
        has_ddraw_ini: lower_names.iter().any(|p| p == "ddraw.ini"),
        has_dxvk_conf: lower_names.iter().any(|p| p == "dxvk.conf"),
        ddraw_ini_content: None,
    };

    let mut disc_images: Vec<String> = entries
        .iter()
        .filter(|e| {
            let lower = e.rel_path.to_ascii_lowercase();
            DISC_IMAGE_EXTENSIONS.iter().any(|ext| lower.ends_with(ext))
        })
        .map(|e| e.rel_path.clone())
        .collect();
    disc_images.sort();
    disc_images.dedup();

    Ok(GameFacts {
        schema_version: PROFILE_SCHEMA_VERSION,
        primary_executable,
        executables,
        arch,
        engine,
        detected_locale,
        recommended_graphics,
        proxy_dlls,
        bundled_fonts,
        bundled_configs,
        disc_images,
    })
}

fn detect_locale(engine: EngineKind, primary_executable: &str, lower_names: &[String]) -> TextLocale {
    if matches!(engine, EngineKind::UnityIl2Cpp | EngineKind::UnityMono) {
        return TextLocale::Utf8;
    }

    let chosen_lower = primary_executable.to_ascii_lowercase();
    let chosen_is_tc = has_traditional_chinese_cue(&chosen_lower);
    let chosen_is_sc = has_simplified_chinese_cue(&chosen_lower);

    if chosen_is_tc {
        return TextLocale::TraditionalChineseBig5;
    }
    if chosen_is_sc {
        return TextLocale::SimplifiedChineseGbk;
    }

    let dir_is_tc = lower_names.iter().any(|p| {
        p.ends_with("_cht.xp3")
            || p.ends_with("tw.xp3")
            || p.contains("cht_patch")
            || p.contains("tchinese")
            || p.contains("_big5")
    });
    if dir_is_tc {
        return TextLocale::TraditionalChineseBig5;
    }

    let dir_is_sc = lower_names.iter().any(|p| {
        p.ends_with("_chs.xp3")
            || p.ends_with("cn.xp3")
            || p.contains("chs_patch")
            || p.contains("schinese")
    });
    if dir_is_sc {
        return TextLocale::SimplifiedChineseGbk;
    }

    TextLocale::JapaneseShiftJis
}

fn has_traditional_chinese_cue(text: &str) -> bool {
    text.contains("cht")
        || text.contains("_tw")
        || text.contains("tchinese")
        || text.contains("_big5")
}

fn has_simplified_chinese_cue(text: &str) -> bool {
    text.contains("chs") || text.contains("_cn") || text.contains("schinese")
}

fn rank_executables(entries: &[ScannedEntry]) -> Result<Vec<ExecutableCandidate>, ProfileError> {
    let mut normal = Vec::new();
    let mut fallback_excluded = Vec::new();

    for entry in entries {
        let lower = entry.rel_path.to_ascii_lowercase();
        if !lower.ends_with(".exe") {
            continue;
        }
        let file_name = lower.rsplit('/').next().unwrap_or(&lower);
        let is_excluded = EXCLUDED_EXE_KEYWORDS.iter().any(|kw| file_name.contains(kw));
        let score = score_executable(entry, file_name);
        let candidate = ExecutableCandidate {
            rel_path: entry.rel_path.clone(),
            arch: entry.pe_arch,
            score,
        };
        if is_excluded {
            fallback_excluded.push(candidate);
        } else {
            normal.push(candidate);
        }
    }

    let mut candidates = if normal.is_empty() {
        fallback_excluded
    } else {
        normal
    };
    if candidates.is_empty() {
        return Err(ProfileError::NoExecutableFound);
    }

    candidates.sort_by(|a, b| {
        b.score
            .cmp(&a.score)
            .then_with(|| a.rel_path.cmp(&b.rel_path))
    });
    Ok(candidates)
}

fn score_executable(entry: &ScannedEntry, file_name_lower: &str) -> i32 {
    let mut score = 0i32;
    // 优先根目录可执行文件
    if !entry.rel_path.contains('/') {
        score += 50;
    }
    // 优先常见中文汉化启动器命名
    if has_simplified_chinese_cue(file_name_lower) || has_traditional_chinese_cue(file_name_lower) {
        score += 30;
    }
    if file_name_lower == "siglusengine.exe"
        || file_name_lower == "bgi.exe"
        || file_name_lower == "cs2.exe"
    {
        score += 20;
    }
    if entry.pe_arch.is_some() {
        score += 10;
    }
    score
}

/// 扫描本地游戏目录（最多两层深度）并生成只读识别结果 [`GameFacts`]。
pub fn detect_facts(game_dir: &Path) -> Result<GameFacts, ProfileError> {
    let mut scanned = Vec::new();
    scan_dir_bounded(game_dir, game_dir, 0, 2, &mut scanned)?;
    let mut facts = build_facts_from_entries(&scanned)?;

    if facts.bundled_configs.has_ddraw_ini
        && let Some(entry) = scanned
            .iter()
            .find(|e| e.rel_path.eq_ignore_ascii_case("ddraw.ini"))
    {
        let ini_path = game_dir.join(&entry.rel_path);
        if let Ok(meta) = fs::metadata(&ini_path)
            && meta.len() <= MAX_DDRAW_INI_BYTES
            && let Ok(bytes) = fs::read(&ini_path)
        {
            facts.bundled_configs.ddraw_ini_content =
                Some(String::from_utf8_lossy(&bytes).into_owned());
        }
    }

    Ok(facts)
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
