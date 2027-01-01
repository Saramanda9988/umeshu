//! PE 头部解析、目录扫描与游戏指纹识别逻辑。

use crate::engine::{self, Region, Sample};
use crate::types::{
    BundledConfigs, EngineKind, ExecutableArch, ExecutableCandidate, GameFacts, GraphicsPath,
    PROFILE_SCHEMA_VERSION, ProfileError, ScannedEntry, TextLocale,
};
use std::collections::HashSet;
use std::fs;
use std::io::{Read, Seek, SeekFrom};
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
    "installing",
    "bhvc.exe",
    "unitycrashhandler",
    "vcredist",
    "dxsetup",
];

/// Common runtime imports without an application-local copy that merit a launch diagnostic.
const RUNTIME_DLLS: &[&str] = &[
    "mfc42.dll",
    "mfc42u.dll",
    "mfc140.dll",
    "mfc140u.dll",
    "mscoree.dll",
    "msvcr110.dll",
    "msvcp110.dll",
    "msxml3.dll",
    "msxml6.dll",
    "wmp.dll",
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

/// 单个 PE 节区的 RVA 与文件偏移映射元数据。
#[derive(Debug, Clone, Copy)]
struct PeSection {
    virtual_address: u32,
    virtual_size: u32,
    raw_pointer: u32,
    raw_size: u32,
    executable: bool,
}

/// PE 数据目录的位置与节区表。
struct PeDirectoryLayout {
    image_base: u64,
    directory_rva: u32,
    directory_size: u32,
    sections: Vec<PeSection>,
    size_of_headers: u32,
}

const MAX_PE_SECTIONS: usize = 96;
const MAX_IMPORT_DESCRIPTORS: usize = 512;
const MAX_IMPORT_DLL_NAME_LEN: usize = 256;
const PE_HEADER_READ_LIMIT: usize = 64 * 1024;

fn parse_pe_directory(header_bytes: &[u8], index: usize) -> Option<PeDirectoryLayout> {
    if header_bytes.len() < 0x40 || &header_bytes[0..2] != b"MZ" {
        return None;
    }
    let pe_offset = u32::from_le_bytes(header_bytes[0x3c..0x40].try_into().ok()?) as usize;
    let coff_offset = pe_offset.checked_add(4)?;
    let opt_offset = coff_offset.checked_add(20)?;
    if opt_offset > header_bytes.len() || &header_bytes[pe_offset..coff_offset] != b"PE\0\0" {
        return None;
    }

    let num_sections =
        u16::from_le_bytes(header_bytes[coff_offset + 2..coff_offset + 4].try_into().ok()?) as usize;
    let opt_size = u16::from_le_bytes(
        header_bytes[coff_offset + 16..coff_offset + 18]
            .try_into()
            .ok()?,
    ) as usize;
    let sec_table_offset = opt_offset.checked_add(opt_size)?;
    if sec_table_offset > header_bytes.len() || opt_size < 2 {
        return None;
    }

    let opt_magic = u16::from_le_bytes(header_bytes[opt_offset..opt_offset + 2].try_into().ok()?);
    let (rva_count_rel, data_dir_rel) = match opt_magic {
        0x010b => (92usize, 96usize),  // PE32
        0x020b => (108usize, 112usize), // PE32+
        _ => return None,
    };

    if opt_size < data_dir_rel.checked_add(8 * (index + 1))? {
        return None;
    }
    let size_of_headers = if opt_size >= 64 {
        u32::from_le_bytes(
            header_bytes[opt_offset + 60..opt_offset + 64]
                .try_into()
                .ok()?,
        )
    } else {
        0
    };
    let num_rva_and_sizes = u32::from_le_bytes(
        header_bytes[opt_offset + rva_count_rel..opt_offset + rva_count_rel + 4]
            .try_into()
            .ok()?,
    );
    if num_rva_and_sizes as usize <= index {
        return None;
    }

    let dir_offset = opt_offset
        .checked_add(data_dir_rel)?
        .checked_add(index * 8)?;
    let dir_offset_end = dir_offset.checked_add(8)?;
    if dir_offset_end > header_bytes.len() {
        return None;
    }
    let directory_rva =
        u32::from_le_bytes(header_bytes[dir_offset..dir_offset + 4].try_into().ok()?);
    let directory_size = u32::from_le_bytes(
        header_bytes[dir_offset + 4..dir_offset + 8]
            .try_into()
            .ok()?,
    );
    if directory_rva == 0 {
        return None;
    }

    let capped_sections = num_sections.min(MAX_PE_SECTIONS);
    let mut sections = Vec::with_capacity(capped_sections);
    for i in 0..capped_sections {
        let Some(off) = i.checked_mul(40).and_then(|d| sec_table_offset.checked_add(d)) else {
            break;
        };
        let Some(end) = off.checked_add(40) else {
            break;
        };
        if end > header_bytes.len() {
            break;
        }
        sections.push(PeSection {
            virtual_size: u32::from_le_bytes(header_bytes[off + 8..off + 12].try_into().ok()?),
            virtual_address: u32::from_le_bytes(header_bytes[off + 12..off + 16].try_into().ok()?),
            raw_size: u32::from_le_bytes(header_bytes[off + 16..off + 20].try_into().ok()?),
            executable: header_bytes[off + 39] & 0x20 != 0,
            raw_pointer: u32::from_le_bytes(header_bytes[off + 20..off + 24].try_into().ok()?),
        });
    }

    let image_base = if opt_magic == 0x010b {
        u64::from(u32::from_le_bytes(
            header_bytes[opt_offset + 28..opt_offset + 32]
                .try_into()
                .ok()?,
        ))
    } else {
        u64::from_le_bytes(
            header_bytes[opt_offset + 24..opt_offset + 32]
                .try_into()
                .ok()?,
        )
    };
    Some(PeDirectoryLayout {
        image_base,
        directory_rva,
        directory_size,
        sections,
        size_of_headers,
    })
}

impl PeDirectoryLayout {
    fn rva_to_offset(&self, rva: u32) -> Option<u64> {
        for sec in &self.sections {
            let span = sec.virtual_size.max(sec.raw_size);
            if rva >= sec.virtual_address {
                let delta = rva - sec.virtual_address;
                if delta < span && delta < sec.raw_size {
                    return u64::from(sec.raw_pointer).checked_add(u64::from(delta));
                }
            }
        }
        if rva < self.size_of_headers {
            return Some(u64::from(rva));
        }
        None
    }
}

fn parse_import_dlls_with_reader<F>(header: &[u8], mut read_at: F) -> Vec<String>
where
    F: FnMut(u64, &mut [u8]) -> Option<usize>,
{
    let mut dlls = Vec::new();
    for index in [1, 13] {
        if let Some(layout) = parse_pe_directory(header, index) {
            scan_imports(&layout, index == 13, &mut read_at, &mut dlls);
        }
    }
    dlls
}

fn scan_imports<F>(layout: &PeDirectoryLayout, delay: bool, read_at: &mut F, dlls: &mut Vec<String>)
where
    F: FnMut(u64, &mut [u8]) -> Option<usize>,
{
    let stride = if delay { 32 } else { 20 };
    let count = match layout.directory_size {
        0 if !delay => MAX_IMPORT_DESCRIPTORS,
        size => (size as usize / stride).min(MAX_IMPORT_DESCRIPTORS),
    };
    let mut desc = [0u8; 32];
    let desc = &mut desc[..stride];
    let mut name_buf = [0u8; MAX_IMPORT_DLL_NAME_LEN];
    for i in 0..count {
        let Some(desc_rva) = layout.directory_rva.checked_add((i * stride) as u32) else {
            break;
        };
        let Some(desc_off) = layout.rva_to_offset(desc_rva) else {
            break;
        };
        if read_at(desc_off, desc) != Some(stride) || desc.iter().all(|&b| b == 0) {
            break;
        }
        let name_rva = if delay {
            let name = u32::from_le_bytes(desc[4..8].try_into().unwrap());
            match u32::from_le_bytes(desc[..4].try_into().unwrap()) {
                1 => name,
                // Legacy ImgDelayDescr stores an absolute VA in a DWORD.
                0 => {
                    let Some(rva) = u64::from(name).checked_sub(layout.image_base) else {
                        continue;
                    };
                    rva as u32
                }
                _ => continue,
            }
        } else {
            u32::from_le_bytes(desc[12..16].try_into().unwrap())
        };
        if name_rva == 0 {
            continue;
        }
        let Some(name_off) = layout.rva_to_offset(name_rva) else {
            continue;
        };
        let Some(n) = read_at(name_off, &mut name_buf) else {
            continue;
        };
        let Some(nul_pos) = name_buf[..n].iter().position(|&b| b == 0) else {
            continue;
        };
        if nul_pos == 0 {
            continue;
        }
        let raw_name = &name_buf[..nul_pos];
        if !raw_name.iter().all(|b| b.is_ascii_graphic()) {
            continue;
        }
        let lower = String::from_utf8_lossy(raw_name).to_ascii_lowercase();
        if !dlls.contains(&lower) {
            dlls.push(lower);
        }
    }
}

/// 解析 PE32 / PE32+ 常规与延迟导入表中的所有 DLL 名称（统一小写、去重，防御畸形输入）。
#[must_use]
pub fn parse_pe_import_dlls(bytes: &[u8]) -> Vec<String> {
    let header_len = bytes.len().min(PE_HEADER_READ_LIMIT);
    parse_import_dlls_with_reader(&bytes[..header_len], |offset, buf| {
        let start = usize::try_from(offset).ok()?;
        let available = bytes.get(start..)?;
        let len = available.len().min(buf.len());
        buf[..len].copy_from_slice(&available[..len]);
        Some(len)
    })
}

fn imports_dxvk_api(import_dlls: &[String]) -> bool {
    import_dlls.iter().any(|d| {
        matches!(
            d.as_str(),
            "d3d8.dll" | "d3d9.dll" | "d3d11.dll" | "dxgi.dll" | "d2d1.dll"
        ) || (d.starts_with("d3d10") && d.ends_with(".dll"))
    })
}

fn uses_legacy_d3d(dlls: &[String]) -> bool {
    dlls.iter()
        .any(|dll| matches!(dll.as_str(), "d3dim.dll" | "d3dim700.dll"))
}

fn imports_any_graphics_api(import_dlls: &[String]) -> bool {
    uses_legacy_d3d(import_dlls)
        || imports_dxvk_api(import_dlls)
        || import_dlls
            .iter()
            .any(|d| matches!(d.as_str(), "opengl32.dll" | "ddraw.dll"))
}

fn prefers_ddraw_only(import_dlls: &[String]) -> bool {
    import_dlls.iter().any(|d| d == "ddraw.dll") && !imports_dxvk_api(import_dlls)
}

/// 判断常规导入表或延迟导入表是否包含 `opengl32.dll` 且未导入 Direct3D、DXGI、Direct2D 或 DirectDraw。
#[must_use]
pub fn prefers_opengl_vulkan(import_dlls: &[String]) -> bool {
    let has_opengl = import_dlls.iter().any(|d| d == "opengl32.dll");
    if !has_opengl {
        return false;
    }
    !uses_legacy_d3d(import_dlls)
        && !imports_dxvk_api(import_dlls)
        && !import_dlls.iter().any(|d| d == "ddraw.dll")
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
        | EngineKind::Artemis
        | EngineKind::YuRis => GraphicsPath::DxvkVulkan,
        EngineKind::Kirikiri | EngineKind::Bgi | EngineKind::CatSystem2 => GraphicsPath::CncDdraw,
        _ => match arch {
            ExecutableArch::X64 => GraphicsPath::DxvkVulkan,
            ExecutableArch::X86 => GraphicsPath::CncDdraw,
        },
    }
}

/// 基于扫描摘要推导只读游戏事实 [`GameFacts`]（纯函数，无文件系统副作用）。
pub fn build_facts_from_entries(entries: &[ScannedEntry]) -> Result<GameFacts, ProfileError> {
    build_facts(entries, |names, primary| {
        (engine::identify(names, primary, None, None), None)
    })
}

fn build_facts(
    entries: &[ScannedEntry],
    identify: impl FnOnce(&[String], &str) -> (engine::Evidence, Option<TextLocale>),
) -> Result<GameFacts, ProfileError> {
    let lower_names: Vec<String> = entries
        .iter()
        .map(|e| e.rel_path.to_ascii_lowercase())
        .collect();

    let executables = rank_executables(entries)?;
    let primary = &executables[0];
    let primary_executable = primary.rel_path.clone();
    let arch = primary.arch.unwrap_or(ExecutableArch::X86);

    let (evidence, locale_fallback) = identify(&lower_names, &primary_executable);
    let engine = evidence.engine;
    let detected_locale = detect_locale(engine, &primary_executable, &lower_names, locale_fallback);
    let has_ddraw_ini = lower_names.iter().any(|p| p == "ddraw.ini");
    let recommended_graphics = if uses_legacy_d3d(&lower_names) {
        GraphicsPath::GdiDirtySurface
    } else if has_ddraw_ini {
        GraphicsPath::CncDdraw
    } else {
        recommended_graphics_for(engine, arch)
    };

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
        has_ddraw_ini,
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
        engine_version: evidence.version,
        archive_formats: evidence.formats.into_iter().collect(),
        detected_locale,
        recommended_graphics,
        proxy_dlls,
        bundled_fonts,
        bundled_configs,
        disc_images,
        missing_runtime_dlls: Vec::new(),
    })
}

fn detect_locale(
    engine: EngineKind,
    primary_executable: &str,
    lower_names: &[String],
    fallback: Option<TextLocale>,
) -> TextLocale {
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

    let file_name = primary_executable
        .rsplit('/')
        .next()
        .unwrap_or(primary_executable);
    if has_gbk_only_hanzi_without_kana(file_name) {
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

    let modern = matches!(
        engine,
        EngineKind::Godot | EngineKind::RenPy | EngineKind::Tyrano
    );
    let kana = file_name
        .chars()
        .any(|c| ('\u{3040}'..='\u{30ff}').contains(&c));
    fallback.unwrap_or(if modern && !kana {
        TextLocale::Utf8
    } else {
        TextLocale::JapaneseShiftJis
    })
}

/// CJK 统一表意文字区间边界（共 20,992 个码位 = 328 × 64 位）。
const HANZI_RANGE_START: u32 = 0x4e00;
const HANZI_RANGE_END: u32 = 0x9fff;

/// `GB2312 \ CP932` 在 `U+4E00..=U+9FFF` 内的精确位图（共 3,385 字，2,624 字节）。
///
/// 相比完整 `CP936 \ CP932`（14,220 字，其中包含 7,534 个 Big5 繁体字与大量罕见扩展字，
/// 如「黃」「說」「淚」「啟」），取 GB2312 交集可在保留常见简体独有汉字（含「你」「时」
/// 「线」「语」「说」等）的同时避免将繁体或生僻字误判为 GBK。
///
/// 由 Python 对比标准库 `gb2312` 与 `cp932` 生成，按小端位序索引：
/// `bit = (cp - 0x4e00) % 64`, `word = (cp - 0x4e00) / 64`。
const GB2312_ONLY_HANZI_BITSET: [u64; 328] = [
    0x641118b43c081000, 0x00010243101d1380, 0x882402800408a000, 0xa0281d00000a0228,
    0x00040cf5cb800000, 0x401010b981000000, 0x000017e800800210, 0x0002274050008020,
    0x5400400011001000, 0xc880000000005000, 0x0c0003a800000100, 0x0008104000000000,
    0x00000000000008c0, 0x2a19000000620000, 0x1800800018000102, 0x9808881000028081,
    0xa00029010f442006, 0x0000008210030007, 0x800c010660090006, 0x0001000000410800,
    0x4000404000000000, 0x0400089e8060c000, 0x8000000c20203a60, 0x3a20004101020002,
    0x0036818a40ec0040, 0x010400541bfd0808, 0x881224c82e700004, 0x10080480f6bff040,
    0x9081149d08020202, 0x01e074f20021060a, 0x6aaa000000128106, 0x002c9d62204e3200,
    0x8a003098c000d103, 0x1842020413902000, 0x0080800800084020, 0x40322816a0100400,
    0x4608d60800000440, 0x18c8a901fc803000, 0x01146ac208041078, 0x2100a01027208004,
    0x0000000140022080, 0x0000102000003010, 0x1000020006040203, 0x0048000000000000,
    0x1610801080102090, 0x0240000000400806, 0x0000ce00408401c0, 0x0200100821840400,
    0x00160008000811f0, 0x04f0008000200400, 0x012c040000000000, 0x0002080111140000,
    0x0090000000800000, 0x2000140402080000, 0x60000c0340080012, 0x1a00000000000000,
    0x001010a031300000, 0x8400004802000204, 0xa020200c1fc02106, 0x0000007000040812,
    0x601060504000004c, 0x0010080029000480, 0x0000000002000000, 0x0000820400000020,
    0x180240c011318122, 0x0000000048000004, 0x42080020c21b0841, 0x0000040000060000,
    0x0600040100000105, 0x0800001001250001, 0x0020000010200200, 0x4000648200078250,
    0x982000000010247f, 0xbf48008000000000, 0x0802b90020000000, 0x0000fa4020000c00,
    0x0000085800000000, 0x0000000000020000, 0x0080010020000800, 0x0020000000160004,
    0x6080103401a08840, 0x0009bec000161008, 0x8000013784000000, 0x301003ec84404010,
    0x0204043f6c404000, 0x0002200ec000486c, 0x1589600000010484, 0xa104240140006000,
    0xa000040348111827, 0x02002000401405f2, 0x05a01000024200b4, 0x0000001040810001,
    0x0000402000040200, 0x0000080008001200, 0x0000020000080800, 0x00c1c00000404000,
    0x4000000022000000, 0x4080000204781000, 0x0000018000001004, 0x0000000008000000,
    0x0020800000010400, 0x000003000000110d, 0x00212da841000012, 0x2001002112040008,
    0x408800002002dfa1, 0x00000b7700201620, 0x0000000000000040, 0x1023000000000005,
    0x0000201180010000, 0x0002004800800004, 0x00802900000023d1, 0x0000000188100000,
    0x4002810001000000, 0x1202002008010000, 0x00000a0000020000, 0x0000000000000000,
    0x0000001400000000, 0x100000a000000040, 0x000000020c0c0086, 0x2220040202a08006,
    0x2025c7c6876120e0, 0x02500212081006c0, 0x000426f880108220, 0x7de0480140510000,
    0x1202408004004082, 0x10000001401eedc8, 0x80004fdbe0120204, 0x0000000120400010,
    0x0014000000d37000, 0x0000000000180010, 0x0812008000000268, 0x0200037784808082,
    0x0048a61000000000, 0x00040004400028c0, 0x0040008010003200, 0x0000000040060200,
    0x0220000800000000, 0xc060300040008000, 0x3082000030700001, 0x0080bbd00900040f,
    0x0003800001690400, 0x050c010040000420, 0x0028000101000000, 0x0000000000000000,
    0x0382000020000000, 0x8420c04000402000, 0x019120008000ac10, 0x0c1fc10040002102,
    0x030210064028400a, 0x4000b00100052000, 0x0481c80488024000, 0x0004028002038000,
    0x100111000c018400, 0x0080200000800000, 0x0400030010014083, 0x8010801040040000,
    0x4020220002008000, 0x0204000000004121, 0x0011d01382c40008, 0x02020dd000400310,
    0xd1282e600ba11429, 0x0000880840102009, 0x0006001000020000, 0x120280000113c020,
    0x0060a10406002000, 0x200010040003000a, 0x0020068480043031, 0xe140180000000000,
    0x5b813208b5c22203, 0x0080640000e51081, 0x021f002299000200, 0x0484000002200200,
    0x0810001040080020, 0x0100808018000040, 0x0800000004000000, 0x2100a80000002048,
    0x020800084000004c, 0x0180000000020000, 0x0008316130022041, 0x2000000040400000,
    0x55024c1000300008, 0x4a8400050d000080, 0x00001bc400010021, 0x50024402060a0000,
    0x0000004000409800, 0x3810000000000002, 0x1000040070020000, 0x0000010002a03182,
    0x0000008000000000, 0x0080000000000000, 0x0000004000000000, 0x0000000000000000,
    0x0000000000000000, 0x0000000000000080, 0xe7efbfff80000000, 0xfdffefefffbfffff,
    0x003fffffbffefbff, 0x4012000604800014, 0x9001008080000002, 0x0002402081004000,
    0x01a206e500502000, 0x000206000010380c, 0xf080481190000009, 0x044d3f8010802007,
    0x01441000415fe000, 0x7800228106001500, 0x0800044009020000, 0x000010000000140a,
    0x4813a10e00100051, 0xa619000000008a10, 0x409147121182c514, 0x008080110120fd92,
    0x140830800c329180, 0x2100fffbdc1200c8, 0x17dd020019040040, 0x0300042220108001,
    0x000001f031028042, 0x0148000016020000, 0x2400800000805380, 0x00010069a0080000,
    0x1f80080000001000, 0x0e14001040400000, 0x0080000000008020, 0x8000000000080000,
    0x1100028000020020, 0xf400500400028000, 0x0432118030002007, 0x001f000001038401,
    0x4002400e40a80080, 0x7801003000000180, 0x0020310000880928, 0x00004420080a0400,
    0x1004000008080408, 0x0000523000100020, 0x1000200010000030, 0x0003003c00044240,
    0x001100020e000000, 0x0800000000000000, 0x0000000000000000, 0x000888204043dff6,
    0x4000000000000080, 0x0000000000000000, 0x0000000000000400, 0x0000000000000000,
    0x0000000000000000, 0x0000000000000000, 0xf7fdefff00000000, 0xfffffbfffffeff7f,
    0x007fffffbffffdff, 0x0008000000000280, 0x0000000000000000, 0x0000000000000000,
    0xfffffffee0000000, 0x0020000f7f79ffff, 0x9132000080120810, 0x2f80101040824058,
    0x2602d20c00101020, 0x8001b24000060803, 0x0404000050018000, 0x0000000000004000,
    0x0000000000000000, 0xfffffbc000000000, 0x62400a0007fbeffe, 0x00084110fb290182,
    0x0800a04008040614, 0x0010000408800010, 0x4e5950062aa80900, 0x411088c0308b80b0,
    0x0202800c40000010, 0xe253c01264818048, 0x000060080c021020, 0x0000000000000400,
    0x0000000000000000, 0x0010000000000000, 0x0000400000004000, 0x0000000000000100,
    0x4000000000000000, 0x0000040000000000, 0x0000000000008000, 0x0000000000000400,
    0x4000000000000000, 0x0000080000000000, 0xfffffffffebdffe0, 0xf7ffffbffbe77f7f,
    0xdff7ff7eefffffff, 0x804fbffefbdff6f7, 0x0000000000000000, 0x7fffef0000000000,
    0x307a0004a6f7ff7f, 0x00100382003003e0, 0x6008000000010000, 0x4008820100048000,
    0x0000200000000202, 0x0048002008080000, 0x0004800000160000, 0x00001ec000000000,
    0x0000000000000000, 0xffe0000000000000, 0x000000f7fddbb7ff, 0x00000180472e4000,
    0x0000000000002000, 0xb4f7ffa800100000, 0x00000000003fadf3, 0x0000000000000000,
    0x0000000000000000, 0xfffbf00000000000, 0x04c200bffdcf9df7, 0x0200000200001826,
    0x0000000000088108, 0x0000000000000380, 0x0000000000000000, 0x0000000000000000,
    0x0000000000000000, 0x9000000000000000, 0x3dff6bffdc3769e6, 0x00000004f3f9fcf8,
    0x0000000000000000, 0x0000000000000000, 0x0000000000000000, 0x0000000000000000,
    0xe7eebf6f80000000, 0x400b3fd85da2dffe, 0x2010000000000084, 0x4000068480000200,
    0x2280800402812800, 0x8000000000030010, 0x000000008e001ff9, 0x0000000000000000,
];

fn is_gb2312_only_hanzi(ch: char) -> bool {
    let cp = ch as u32;
    if !(HANZI_RANGE_START..=HANZI_RANGE_END).contains(&cp) {
        return false;
    }
    let idx = (cp - HANZI_RANGE_START) as usize;
    ((GB2312_ONLY_HANZI_BITSET[idx >> 6] >> (idx & 63)) & 1) != 0
}

fn has_gbk_only_hanzi_without_kana(file_name: &str) -> bool {
    let mut has_gbk_only = false;
    for ch in file_name.chars() {
        if ('\u{3040}'..='\u{30ff}').contains(&ch) {
            return false;
        }
        if is_gb2312_only_hanzi(ch) {
            has_gbk_only = true;
        }
    }
    has_gbk_only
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
    let mut scripts = Vec::new();
    let mut fallback_excluded = Vec::new();

    for entry in entries {
        let lower = entry.rel_path.to_ascii_lowercase();
        if lower.ends_with(".bat") {
            scripts.push(ExecutableCandidate {
                rel_path: entry.rel_path.clone(),
                arch: None,
                score: -1,
            });
            continue;
        }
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
    candidates.extend(scripts);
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
    } else if has_gbk_only_hanzi_without_kana(file_name_lower) {
        score += 25;
    }
    if engine::is_engine_program(file_name_lower) {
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
    let mut facts = build_facts(&scanned, |names, primary| {
        let info = read_pe_version_info(&game_dir.join(primary));
        let samples: Vec<_> = engine::sample_plan(names)
            .into_iter()
            .filter_map(|(index, region)| {
                read_sample(
                    &game_dir.join(&scanned[index].rel_path),
                    &names[index],
                    region,
                )
            })
            .collect();
        let evidence = engine::identify(names, primary, info.as_ref(), Some(&samples));
        let dir_name = game_dir
            .file_name()
            .and_then(|s| s.to_str())
            .unwrap_or_default()
            .to_ascii_lowercase();
        let locale = if has_traditional_chinese_cue(&dir_name) {
            Some(TextLocale::TraditionalChineseBig5)
        } else if has_simplified_chinese_cue(&dir_name)
            || has_gbk_only_hanzi_without_kana(&dir_name)
        {
            Some(TextLocale::SimplifiedChineseGbk)
        } else {
            info.and_then(|info| info.locale)
        };
        (evidence, locale)
    })?;
    let inspect_d2d = matches!(
        facts.engine,
        EngineKind::Kirikiri | EngineKind::GenericWindows
    );
    let mut plugin_d2d = false;
    let mut plugin_d3d7 = false;
    let mut primary_imports = Vec::new();
    let mut companion_d3d7 = false;
    let mut companion_gl = false;
    let mut companion_ddraw = false;
    let mut directx = false;
    let bundled_runtimes: HashSet<_> = scanned
        .iter()
        .map(|e| e.rel_path.to_ascii_lowercase())
        .filter(|p| RUNTIME_DLLS.contains(&p.rsplit('/').next().unwrap_or(p)))
        .collect();
    let candidates: HashSet<_> = facts
        .executables
        .iter()
        .filter(|c| !c.rel_path.contains('/') || c.rel_path == facts.primary_executable)
        .map(|c| c.rel_path.as_str())
        .collect();
    for entry in &scanned {
        if entry.rel_path.ends_with('/') {
            continue;
        }
        let path = Path::new(&entry.rel_path);
        let candidate = candidates.contains(entry.rel_path.as_str());
        if inspect_d2d
            && path
                .file_name()
                .is_some_and(|n| n.eq_ignore_ascii_case("drawdeviced2d.dll"))
        {
            plugin_d2d = true;
        }
        // 仅 PE 候选与插件需要读取导入表，封包由有界取样逻辑处理。
        if !candidate {
            if inspect_d2d
                && !plugin_d2d
                && path.extension().is_some_and(|ext| {
                    ext.eq_ignore_ascii_case("dll") || ext.eq_ignore_ascii_case("tpm")
                })
            {
                let imports = read_pe_import_dlls(&game_dir.join(path));
                plugin_d2d = imports.iter().any(|dll| dll == "d2d1.dll");
                plugin_d3d7 |= uses_legacy_d3d(&imports);
            }
            continue;
        }
        let imports = read_pe_import_dlls(&game_dir.join(path));
        for dll in &imports {
            if RUNTIME_DLLS.contains(&dll.as_str())
                && !bundled_runtimes.contains(dll)
                && !path.parent().is_some_and(|parent| {
                    let local = parent.join(dll).to_string_lossy().to_ascii_lowercase();
                    bundled_runtimes.contains(&local)
                })
            {
                facts.missing_runtime_dlls.push(dll.clone());
            }
        }
        directx |= imports_dxvk_api(&imports);
        if entry.rel_path == facts.primary_executable {
            primary_imports = imports;
        } else {
            companion_d3d7 |= uses_legacy_d3d(&imports);
            companion_gl |= prefers_opengl_vulkan(&imports);
            companion_ddraw |= prefers_ddraw_only(&imports);
        }
    }
    facts.missing_runtime_dlls.sort();
    facts.missing_runtime_dlls.dedup();
    let thin_launcher = !imports_any_graphics_api(&primary_imports);
    // 吉里吉里绘图插件显式选择 Direct2D，优先级高于随包的 DirectDraw 配置。
    // cnc-ddraw 缺少 IDirect3D7::CreateDevice，保留 Wine 内置 DirectDraw。
    if uses_legacy_d3d(&primary_imports)
        || (thin_launcher && companion_d3d7)
        || (plugin_d3d7 && !plugin_d2d && !directx)
        || facts.recommended_graphics == GraphicsPath::GdiDirtySurface
    {
        facts.recommended_graphics = GraphicsPath::GdiDirtySurface;
    } else if plugin_d2d {
        facts.recommended_graphics = GraphicsPath::DxvkVulkan;
    } else if facts.bundled_configs.has_ddraw_ini {
        facts.recommended_graphics = GraphicsPath::CncDdraw;
    } else if directx && !prefers_ddraw_only(&primary_imports) {
        facts.recommended_graphics = GraphicsPath::DxvkVulkan;
    } else if prefers_opengl_vulkan(&primary_imports) || (thin_launcher && companion_gl) {
        facts.recommended_graphics = GraphicsPath::OpenGlVulkan;
    } else if prefers_ddraw_only(&primary_imports) || (thin_launcher && companion_ddraw) {
        facts.recommended_graphics = GraphicsPath::CncDdraw;
    }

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

fn read_sample(path: &Path, name: &str, region: Region) -> Option<Sample> {
    const LIMIT: u64 = 64;
    let mut file = fs::File::open(path).ok()?;
    let len = file.metadata().ok()?.len();
    let size = len.min(LIMIT) as usize;
    let mut head = Vec::new();
    let mut tail = Vec::new();
    if matches!(region, Region::Head | Region::Both) {
        head.resize(size, 0);
        file.read_exact(&mut head).ok()?;
    }
    if matches!(region, Region::Tail | Region::Both) {
        if len <= LIMIT && !head.is_empty() {
            tail.clone_from(&head);
        } else {
            file.seek(SeekFrom::Start(len.saturating_sub(LIMIT))).ok()?;
            tail.resize(size, 0);
            file.read_exact(&mut tail).ok()?;
        }
    }
    Some(Sample {
        name: name.to_owned(),
        head,
        tail,
    })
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
        if !file_type.is_dir() && !file_type.is_file() {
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

        if file_type.is_dir() {
            // 保留目录本身的标识，包括空目录和扫描深度边界上的目录。
            out.push(ScannedEntry {
                rel_path: format!("{rel_path}/"),
                pe_arch: None,
            });
            if depth < max_depth {
                scan_dir_bounded(root, &path, depth + 1, max_depth, out)?;
            }
            continue;
        }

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

// Fetch only the DOS, COFF, optional and section headers, even when a game
// embeds large archives or places its resource tree far from the PE header.
fn read_pe_directory(file: &mut fs::File, index: usize) -> Option<PeDirectoryLayout> {
    parse_pe_directory(&read_pe_header(file)?, index)
}

fn read_pe_header(file: &mut fs::File) -> Option<Vec<u8>> {
    let mut dos = [0; 64];
    file.read_exact(&mut dos).ok()?;
    if &dos[..2] != b"MZ" {
        return None;
    }
    let offset = u32::from_le_bytes(dos[60..64].try_into().ok()?) as usize;
    if !(dos.len()..=PE_HEADER_READ_LIMIT - 24).contains(&offset) {
        return None;
    }
    file.seek(SeekFrom::Start(offset as u64)).ok()?;
    let mut coff = [0; 24];
    file.read_exact(&mut coff).ok()?;
    if &coff[..4] != b"PE\0\0" {
        return None;
    }
    let sections = usize::from(u16::from_le_bytes([coff[6], coff[7]])).min(MAX_PE_SECTIONS);
    let optional_size = usize::from(u16::from_le_bytes([coff[20], coff[21]]));
    let optional = offset + coff.len();
    let end = optional + optional_size + sections * 40;
    if end > PE_HEADER_READ_LIMIT {
        return None;
    }
    let mut header = vec![0; end];
    header[..dos.len()].copy_from_slice(&dos);
    header[offset..optional].copy_from_slice(&coff);
    file.read_exact(&mut header[optional..]).ok()?;
    Some(header)
}

/// 检查 PE32+ DLL 的 CHPE 元数据及实际 ARM64EC 可执行代码范围。
/// ARM64X 与普通 ARM64 共享 Machine，混合映像的 x64 视图也可能标记 AMD64。
#[must_use]
pub fn is_arm64ec_dll(path: &Path) -> bool {
    fn check(file: &mut fs::File) -> Option<bool> {
        const LOAD_CONFIG: usize = 10;
        const CHPE_POINTER: u32 = 200;
        let header = read_pe_header(file)?;
        let layout = parse_pe_directory(&header, LOAD_CONFIG)?;
        let pe = u32::from_le_bytes(header[60..64].try_into().ok()?) as usize;
        let word = |at| u16::from_le_bytes([header[at], header[at + 1]]);
        if !matches!(word(pe + 4), 0xaa64 | 0x8664 | 0xa641)
            || word(pe + 22) & 0x2000 == 0
            || word(pe + 24) != 0x20b
            || layout.directory_size < CHPE_POINTER + 8
        {
            return None;
        }
        let length = file.metadata().ok()?.len();
        let mut read = |rva: u32, bytes: &mut [u8]| -> Option<()> {
            let offset = layout.rva_to_offset(rva)?;
            let last = bytes.len() as u32 - 1;
            if layout.rva_to_offset(rva.checked_add(last)?)? != offset + u64::from(last) {
                return None;
            }
            file.seek(SeekFrom::Start(offset)).ok()?;
            file.read_exact(bytes).ok()
        };
        // CHPEMetadataPointer is a VA; CodeMap and its entries contain RVAs.
        let mut pointer = [0; 8];
        read(layout.directory_rva.checked_add(CHPE_POINTER)?, &mut pointer)?;
        let metadata = u64::from_le_bytes(pointer).checked_sub(layout.image_base)?;
        let mut table = [0; 12];
        read(metadata.try_into().ok()?, &mut table)?;
        let map = u32::from_le_bytes(table[4..8].try_into().ok()?);
        let count = u32::from_le_bytes(table[8..12].try_into().ok()?);
        if !(1..=4096).contains(&count) || map == 0 {
            return None;
        }
        let mut ranges = vec![0; count as usize * 8];
        read(map, &mut ranges)?;
        for entry in ranges.chunks_exact(8) {
            let start = u32::from_le_bytes(entry[..4].try_into().ok()?);
            let size = u32::from_le_bytes(entry[4..].try_into().ok()?);
            // IMAGE_ARM64EC_CODE_RANGE_ENTRY: low bits 0=ARM64, 1=ARM64EC, 2=x64.
            if start & 3 != 1 || size == 0 {
                continue;
            }
            let rva = start & !3;
            if layout.sections.iter().any(|section| {
                section.executable && rva.checked_sub(section.virtual_address).is_some_and(|delta| {
                    delta.checked_add(size).is_some_and(|end| {
                        end <= section.raw_size && u64::from(section.raw_pointer) + u64::from(end) <= length
                    })
                })
            }) {
                return Some(true);
            }
        }
        Some(false)
    }
    fs::File::open(path).ok().and_then(|mut f| check(&mut f)) == Some(true)
}

fn read_pe_import_dlls(path: &Path) -> Vec<String> {
    let Ok(mut file) = fs::File::open(path) else {
        return Vec::new();
    };
    let Some(header) = read_pe_header(&mut file) else {
        return Vec::new();
    };
    parse_import_dlls_with_reader(&header, |offset, buf| {
        file.seek(SeekFrom::Start(offset)).ok()?;
        let mut total = 0usize;
        while total < buf.len() {
            match file.read(&mut buf[total..]) {
                Ok(0) => break,
                Ok(read) => total += read,
                Err(_) => return None,
            }
        }
        Some(total)
    })
}

#[path = "version_resource.rs"]
mod version_resource;
pub use version_resource::{VersionInfo, read_pe_version_info};
