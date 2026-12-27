//! 字体暂存、注册表映射、字形平滑与 Wine 驱动注册表规划。

use crate::{
    DeviceCaps, Platform, RegistryEntry, RegistryValue, StageFile, StageMode, SystemFontInfo,
};
use std::collections::{BTreeMap, HashSet};
use umeshu_profile::{AudioDriver, FontSmoothing, GameFacts, GameSettings, TextLocale};

const FONT_REG_ROOT: &str =
    r"HKEY_LOCAL_MACHINE\Software\Microsoft\Windows NT\CurrentVersion";
const FONTS_REG_PATH: &str =
    r"HKEY_LOCAL_MACHINE\Software\Microsoft\Windows NT\CurrentVersion\Fonts";
const FONT_SUBSTITUTES_PATH: &str =
    r"HKEY_LOCAL_MACHINE\Software\Microsoft\Windows NT\CurrentVersion\FontSubstitutes";
const FONT_LINK_PATH: &str =
    r"HKEY_LOCAL_MACHINE\Software\Microsoft\Windows NT\CurrentVersion\FontLink\SystemLink";
const FONT_ASSOC_CHARSET_PATH: &str =
    r"HKEY_LOCAL_MACHINE\System\CurrentControlSet\Control\FontAssoc\Associated Charset";
const DESKTOP_REG_PATH: &str = r"HKEY_CURRENT_USER\Control Panel\Desktop";
const WINE_DRIVERS_REG_PATH: &str = r"HKEY_CURRENT_USER\Software\Wine\Drivers";

const PREFERRED_CJK_FONTS: &[&str] = &[
    "NotoSansCJK-Regular.ttc",
    "NotoSerifCJK-Regular.ttc",
    "DroidSansFallback.ttf",
];

const JP_ALIASES: &[&str] = &[
    "MS Gothic",
    "MS PGothic",
    "MS UI Gothic",
    "MS Mincho",
    "MS PMincho",
    "Meiryo",
    "Meiryo UI",
    "Yu Gothic",
    "Yu Gothic UI",
    "Yu Mincho",
    "ＭＳ ゴシック",
    "ＭＳ Ｐゴシック",
    "ＭＳ 明朝",
    "ＭＳ Ｐ明朝",
    "メイリオ",
    "游ゴシック",
    "游明朝",
];

const SC_ALIASES: &[&str] = &[
    "SimSun",
    "NSimSun",
    "SimHei",
    "Microsoft YaHei",
    "Microsoft YaHei UI",
    "FangSong",
    "KaiTi",
    "SimSun-ExtB",
    "宋体",
    "新宋体",
    "黑体",
    "微软雅黑",
    "仿宋",
    "楷体",
];

const TC_ALIASES: &[&str] = &[
    "MingLiU",
    "PMingLiU",
    "Microsoft JhengHei",
    "細明體",
    "新細明體",
    "微軟正黑體",
];

const UI_ALIASES: &[&str] = &[
    "MS Shell Dlg",
    "MS Shell Dlg 2",
    "Tahoma",
    "Arial",
    "Segoe UI",
    "System",
    "Fixedsys",
    "Gulim",
    "Batang",
];

const LATIN_ALIASES: &[&str] = &["Courier New", "Times New Roman", "Verdana"];

const EXTRA_LINK_ALIASES: &[&str] = &["Roboto", "DejaVu Sans", "Liberation Sans"];

/// 字体与 Wine 驱动规划输出。
pub(crate) struct FontPlanOutput {
    /// Font assets to install.
    pub stage_files: Vec<StageFile>,
    /// Font and driver configuration.
    pub registry: Vec<RegistryEntry>,
}

/// 根据游戏随包字体、系统字体、区域编码和用户字体/音频设置生成暂存与注册表条目。
pub(crate) fn plan_fonts_and_drivers(
    facts: &GameFacts,
    settings: &GameSettings,
    caps: &DeviceCaps,
    locale: TextLocale,
) -> FontPlanOutput {
    let mut stage_files = Vec::new();
    let mut registry = Vec::new();

    // 1. 随包游戏字体暂存到 drive_c/windows/Fonts/umeshu_game_<idx>_<stem>.<ext>
    stage_bundled_fonts(&facts.bundled_fonts, &mut stage_files, &mut registry);

    // 2. 系统 CJK / Latin 字体选择与注册表 FontSubstitutes / FontLink
    let (cjk, latin) = select_system_fonts(&caps.system_fonts);
    let mut substitutions: Vec<(String, String)> = Vec::new();

    if let Some(cjk_font) = cjk {
        let mut registered_system_fonts = HashSet::new();
        let cjk_ext = font_extension(&cjk_font.file_name);
        let cjk_target_file = if matches!(cjk_ext.as_str(), "ttf" | "otf" | "ttc") {
            "umeshu_cjk.ttc".to_string()
        } else {
            format!("umeshu_cjk.{cjk_ext}")
        };
        stage_files.push(StageFile {
            asset_id: format!("system_font:{}", cjk_font.path),
            target_in_prefix: format!("drive_c/windows/Fonts/{cjk_target_file}"),
            mode: StageMode::SymlinkOrCopy,
            optional: true,
        });
        register_system_font(
            cjk_font,
            &cjk_target_file,
            &mut registered_system_fonts,
            &mut registry,
        );

        if let Some(latin_font) = latin
            && latin_font.path != cjk_font.path
        {
            let latin_ext = font_extension(&latin_font.file_name);
            let latin_target_file = format!("umeshu_latin.{latin_ext}");
            stage_files.push(StageFile {
                asset_id: format!("system_font:{}", latin_font.path),
                target_in_prefix: format!("drive_c/windows/Fonts/{latin_target_file}"),
                mode: StageMode::SymlinkOrCopy,
                optional: true,
            });
            register_system_font(
                latin_font,
                &latin_target_file,
                &mut registered_system_fonts,
                &mut registry,
            );
        }

        let is_serif = cjk_font.file_name.to_ascii_lowercase().contains("serif");
        let jp_family = if is_serif {
            pick_family(cjk_font, &["Noto Serif CJK JP", "Noto Serif CJK SC"])
        } else {
            pick_family(cjk_font, &["Noto Sans CJK JP", "Noto Sans CJK SC"])
        };
        let sc_family = if is_serif {
            pick_family(cjk_font, &["Noto Serif CJK SC", "Noto Serif CJK JP"])
        } else {
            pick_family(cjk_font, &["Noto Sans CJK SC", "Noto Sans CJK JP"])
        };
        let tc_family = if is_serif {
            pick_family(cjk_font, &["Noto Serif CJK TC", "Noto Serif CJK SC"])
        } else {
            pick_family(cjk_font, &["Noto Sans CJK TC", "Noto Sans CJK SC"])
        };
        let ui_family = match locale {
            TextLocale::JapaneseShiftJis => jp_family.clone(),
            TextLocale::TraditionalChineseBig5 => tc_family.clone(),
            TextLocale::SimplifiedChineseGbk | TextLocale::Utf8 => sc_family.clone(),
        };

        for alias in UI_ALIASES {
            upsert_pair(&mut substitutions, alias, &ui_family);
        }
        for alias in JP_ALIASES {
            upsert_pair(&mut substitutions, alias, &jp_family);
        }
        for alias in SC_ALIASES {
            upsert_pair(&mut substitutions, alias, &sc_family);
        }
        for alias in TC_ALIASES {
            upsert_pair(&mut substitutions, alias, &tc_family);
        }

        let latin_family = latin
            .map(|f| pick_family(f, &[]))
            .unwrap_or_else(|| ui_family.clone());
        for alias in LATIN_ALIASES {
            upsert_pair(&mut substitutions, alias, &latin_family);
        }
        let is_mono = |name: &str| name.to_ascii_lowercase().contains("mono");
        if let Some(font) = caps.system_fonts.iter().find(|f| {
            !f.is_latin_fallback
                && (is_mono(&f.file_name) || f.families.iter().any(|name| is_mono(name)))
        }) {
            if font.path != cjk_font.path && latin.is_none_or(|f| f.path != font.path) {
                let mono_target_file = format!("umeshu_mono.{}", font_extension(&font.file_name));
                stage_files.push(StageFile {
                    asset_id: format!("system_font:{}", font.path),
                    target_in_prefix: format!("drive_c/windows/Fonts/{mono_target_file}"),
                    mode: StageMode::SymlinkOrCopy,
                    optional: true,
                });
                register_system_font(
                    font,
                    &mono_target_file,
                    &mut registered_system_fonts,
                    &mut registry,
                );
            }
            for (region, aliases) in [
                ("SC", &["SimSun", "NSimSun"][..]),
                ("JP", &["MS Gothic", "MS Mincho"]),
                ("TC", &["MingLiU"]),
            ] {
                let family = font
                    .families
                    .iter()
                    .find(|name| is_mono(name) && name.ends_with(region))
                    .or_else(|| font.families.iter().find(|name| is_mono(name)))
                    .cloned()
                    .unwrap_or_else(|| pick_family(font, &[]));
                for alias in aliases {
                    upsert_pair(&mut substitutions, alias, &family);
                }
            }
        }

        // 应用用户自定义 font_map 覆盖（跳过 "auto" 或空白值）
        apply_user_font_map(&settings.font_map, &mut substitutions);

        for (alias, target) in &substitutions {
            registry.push(RegistryEntry {
                path: FONT_SUBSTITUTES_PATH.to_string(),
                name: alias.clone(),
                value: RegistryValue::String(target.clone()),
            });
        }

        let default_families = match locale {
            TextLocale::JapaneseShiftJis => dedup_families(&[&jp_family, &sc_family]),
            TextLocale::TraditionalChineseBig5 => {
                dedup_families(&[&tc_family, &sc_family, &jp_family])
            }
            TextLocale::SimplifiedChineseGbk | TextLocale::Utf8 => {
                dedup_families(&[&sc_family, &jp_family])
            }
        };
        let default_links = format_link_entries(&cjk_target_file, &default_families);
        let jp_links =
            format_link_entries(&cjk_target_file, &dedup_families(&[&jp_family, &sc_family]));
        let sc_links =
            format_link_entries(&cjk_target_file, &dedup_families(&[&sc_family, &jp_family]));
        let tc_links = format_link_entries(
            &cjk_target_file,
            &dedup_families(&[&tc_family, &sc_family, &jp_family]),
        );

        let mut linked = HashSet::new();
        let mut link = |name: &str, links: &[String]| {
            if linked.insert(name.to_lowercase()) {
                registry.push(RegistryEntry {
                    path: FONT_LINK_PATH.into(),
                    name: name.into(),
                    value: RegistryValue::MultiSz(links.to_vec()),
                });
            }
        };
        for (alias, target) in &substitutions {
            let links = if JP_ALIASES.contains(&alias.as_str()) {
                &jp_links
            } else if SC_ALIASES.contains(&alias.as_str()) {
                &sc_links
            } else if TC_ALIASES.contains(&alias.as_str()) {
                &tc_links
            } else {
                &default_links
            };
            link(alias, links);
            link(target, links);
        }
        for alias in EXTRA_LINK_ALIASES {
            link(alias, &default_links);
        }
    } else if !settings.font_map.is_empty() {
        apply_user_font_map(&settings.font_map, &mut substitutions);
        for (alias, target) in &substitutions {
            registry.push(RegistryEntry {
                path: FONT_SUBSTITUTES_PATH.to_string(),
                name: alias.clone(),
                value: RegistryValue::String(target.clone()),
            });
        }
    }

    // 2b. FontAssoc\Associated Charset 与 TimeZoneInformation（不依赖系统 CJK 字体探测）
    plan_font_assoc_charset(locale, &mut registry);
    crate::locale::plan_locale_registry(locale, &mut registry);

    // 3. 字形平滑设置
    match settings.font_smoothing {
        FontSmoothing::Game => {}
        FontSmoothing::On => {
            registry.push(RegistryEntry {
                path: DESKTOP_REG_PATH.to_string(),
                name: "FontSmoothing".to_string(),
                value: RegistryValue::String("2".to_string()),
            });
            registry.push(RegistryEntry {
                path: DESKTOP_REG_PATH.to_string(),
                name: "FontSmoothingType".to_string(),
                value: RegistryValue::Dword(2),
            });
        }
        FontSmoothing::Off => {
            registry.push(RegistryEntry {
                path: DESKTOP_REG_PATH.to_string(),
                name: "FontSmoothing".to_string(),
                value: RegistryValue::String("0".to_string()),
            });
            registry.push(RegistryEntry {
                path: DESKTOP_REG_PATH.to_string(),
                name: "FontSmoothingType".to_string(),
                value: RegistryValue::Dword(0),
            });
        }
    }

    // 4. Wine 图形与音频驱动注册表项
    match caps.platform {
        Platform::Android => {
            let audio_val = match settings.audio_driver {
                AudioDriver::Auto | AudioDriver::AAudio => "aaudio",
                AudioDriver::Disabled => "",
            };
            registry.push(RegistryEntry {
                path: WINE_DRIVERS_REG_PATH.to_string(),
                name: "Audio".to_string(),
                value: RegistryValue::String(audio_val.to_string()),
            });
            registry.push(RegistryEntry {
                path: WINE_DRIVERS_REG_PATH.to_string(),
                name: "Graphics".to_string(),
                value: RegistryValue::String("android".to_string()),
            });
        }
        Platform::Macos => {
            if settings.audio_driver == AudioDriver::Disabled {
                registry.push(RegistryEntry {
                    path: WINE_DRIVERS_REG_PATH.to_string(),
                    name: "Audio".to_string(),
                    value: RegistryValue::String(String::new()),
                });
            }
        }
    }

    // 保留 FONT_REG_ROOT 引用说明用于自检
    debug_assert!(FONT_SUBSTITUTES_PATH.starts_with(FONT_REG_ROOT));

    FontPlanOutput {
        stage_files,
        registry,
    }
}

fn plan_font_assoc_charset(locale: TextLocale, out: &mut Vec<RegistryEntry>) {
    let (ansi, oem) = match locale {
        TextLocale::SimplifiedChineseGbk | TextLocale::TraditionalChineseBig5 => ("YES", "YES"),
        TextLocale::JapaneseShiftJis | TextLocale::Utf8 => ("NO", "NO"),
    };

    for (name, val) in [("ANSI(00)", ansi), ("OEM(FF)", oem), ("SYMBOL(02)", "NO")] {
        out.push(RegistryEntry {
            path: FONT_ASSOC_CHARSET_PATH.to_string(),
            name: name.to_string(),
            value: RegistryValue::String(val.to_string()),
        });
    }
}

fn stage_bundled_fonts(
    bundled_fonts: &[String],
    out: &mut Vec<StageFile>,
    registry: &mut Vec<RegistryEntry>,
) {
    let mut seen_names = HashSet::new();
    let mut index = 0usize;
    for rel_path in bundled_fonts {
        let file_name = rel_path.rsplit('/').next().unwrap_or(rel_path);
        if !seen_names.insert(file_name.to_ascii_lowercase()) {
            continue;
        }
        let (raw_stem, raw_ext) = match file_name.rsplit_once('.') {
            Some((s, e)) => (s, e.to_ascii_lowercase()),
            None => (file_name, "ttf".to_string()),
        };
        let sanitized = sanitize_font_stem(raw_stem);
        let target_name = format!("umeshu_game_{index}_{sanitized}.{raw_ext}");
        index += 1;
        registry.push(RegistryEntry {
            path: FONTS_REG_PATH.to_string(),
            name: format!("{target_name} (TrueType)"),
            value: RegistryValue::String(target_name.clone()),
        });
        out.push(StageFile {
            asset_id: format!("game_font:{rel_path}"),
            target_in_prefix: format!("drive_c/windows/Fonts/{target_name}"),
            mode: StageMode::SymlinkOrCopy,
            optional: true,
        });
    }
}

fn register_system_font(
    font: &SystemFontInfo,
    target_file: &str,
    registered: &mut HashSet<String>,
    registry: &mut Vec<RegistryEntry>,
) {
    let mut push_family = |raw_family: &str| {
        let family = raw_family.trim();
        if !family.is_empty() && registered.insert(family.to_lowercase()) {
            registry.push(RegistryEntry {
                path: FONTS_REG_PATH.to_string(),
                name: format!("{family} (TrueType)"),
                value: RegistryValue::String(target_file.to_string()),
            });
        }
    };

    let mut had_family = false;
    for family in &font.families {
        if !family.trim().is_empty() {
            had_family = true;
            push_family(family);
        }
    }
    if !had_family {
        let fallback_stem = font
            .file_name
            .rsplit_once('.')
            .map(|(stem, _)| stem)
            .filter(|stem| !stem.trim().is_empty())
            .unwrap_or(font.file_name.as_str())
            .trim();
        if !fallback_stem.is_empty() {
            push_family(fallback_stem);
        } else {
            let target_stem = target_file
                .rsplit_once('.')
                .map(|(stem, _)| stem)
                .unwrap_or(target_file);
            push_family(target_stem);
        }
    }
}

fn sanitize_font_stem(raw: &str) -> String {
    let mut out = String::new();
    let mut prev_underscore = false;
    for ch in raw.chars() {
        if ch.is_ascii_alphanumeric() || matches!(ch, '.' | '_' | '-') {
            out.push(ch);
            prev_underscore = false;
        } else if !prev_underscore {
            out.push('_');
            prev_underscore = true;
        }
    }
    let trimmed = out.trim_matches('_');
    let truncated: String = trimmed.chars().take(40).collect();
    if truncated.is_empty() {
        "font".to_string()
    } else {
        truncated
    }
}

fn select_system_fonts(
    system_fonts: &[SystemFontInfo],
) -> (Option<&SystemFontInfo>, Option<&SystemFontInfo>) {
    let latin = system_fonts
        .iter()
        .find(|f| f.file_name.eq_ignore_ascii_case("Roboto-Regular.ttf") || f.is_latin_fallback);

    let cjk = PREFERRED_CJK_FONTS
        .iter()
        .find_map(|preferred| {
            system_fonts
                .iter()
                .find(|f| f.file_name.eq_ignore_ascii_case(preferred))
        })
        .or_else(|| system_fonts.iter().find(|f| !f.is_latin_fallback))
        .or(latin);

    (cjk, latin)
}

fn font_extension(file_name: &str) -> String {
    file_name
        .rsplit_once('.')
        .map(|(_, ext)| ext.to_ascii_lowercase())
        .filter(|ext| !ext.is_empty())
        .unwrap_or_else(|| "ttf".to_string())
}

fn pick_family(font: &SystemFontInfo, preferred: &[&str]) -> String {
    for candidate in preferred {
        if font
            .families
            .iter()
            .any(|fam| fam.eq_ignore_ascii_case(candidate))
        {
            return (*candidate).to_string();
        }
    }
    if let Some(first) = font.families.first()
        && !first.trim().is_empty()
    {
        return first.clone();
    }
    match font.file_name.as_str() {
        "NotoSansCJK-Regular.ttc" => preferred
            .first()
            .copied()
            .unwrap_or("Noto Sans CJK SC")
            .to_string(),
        "NotoSerifCJK-Regular.ttc" => preferred
            .first()
            .copied()
            .unwrap_or("Noto Serif CJK SC")
            .to_string(),
        "DroidSansFallback.ttf" => "Droid Sans Fallback".to_string(),
        "Roboto-Regular.ttf" => "Roboto".to_string(),
        other => other
            .rsplit_once('.')
            .map(|(stem, _)| stem)
            .unwrap_or(other)
            .to_string(),
    }
}

fn upsert_pair(list: &mut Vec<(String, String)>, key: &str, value: &str) {
    if let Some((_, existing)) = list.iter_mut().find(|(k, _)| k == key) {
        *existing = value.to_string();
    } else {
        list.push((key.to_string(), value.to_string()));
    }
}

fn apply_user_font_map(font_map: &BTreeMap<String, String>, out: &mut Vec<(String, String)>) {
    for (alias, target) in font_map {
        let alias = alias.trim();
        let target = target.trim();
        if alias.is_empty() || target.is_empty() || target.eq_ignore_ascii_case("auto") {
            continue;
        }
        upsert_pair(out, alias, target);
    }
}

fn dedup_families<'a>(families: &[&'a str]) -> Vec<&'a str> {
    let mut out = Vec::with_capacity(families.len());
    for fam in families {
        if !out.contains(fam) {
            out.push(*fam);
        }
    }
    out
}

fn format_link_entries(file_name: &str, families: &[&str]) -> Vec<String> {
    families
        .iter()
        .map(|fam| format!("{file_name},{fam}"))
        .collect()
}

/// Identify installed font sources and the registry values used by this plan.
pub(crate) fn stamp_key(stages: &[StageFile], registry: &[RegistryEntry]) -> String {
    use std::hash::{DefaultHasher, Hash, Hasher};
    let mut hash = DefaultHasher::new();
    registry.hash(&mut hash);
    for stage in stages
        .iter()
        .filter(|s| s.asset_id.starts_with("game_font:") || s.asset_id.starts_with("system_font:"))
    {
        stage.asset_id.hash(&mut hash);
        stage.target_in_prefix.hash(&mut hash);
    }
    format!("v6|{:016x}", hash.finish())
}

#[cfg(test)]
mod tests {
    use super::*;
    use umeshu_profile::{
        BundledConfigs, EngineKind, ExecutableArch, GraphicsPath, PROFILE_SCHEMA_VERSION,
    };

    fn minimal_facts() -> GameFacts {
        GameFacts {
            schema_version: PROFILE_SCHEMA_VERSION,
            primary_executable: "game.exe".to_string(),
            executables: vec![],
            arch: ExecutableArch::X64,
            engine: EngineKind::UnityIl2Cpp,
            detected_locale: TextLocale::JapaneseShiftJis,
            recommended_graphics: GraphicsPath::DxvkVulkan,
            proxy_dlls: vec![],
            bundled_fonts: vec![],
            bundled_configs: BundledConfigs::default(),
            missing_runtime_dlls: vec![],
            disc_images: vec![],
        }
    }

    #[test]
    fn registers_staged_cjk_latin_and_mono_system_fonts_in_hklm_fonts() {
        let caps = DeviceCaps {
            platform: Platform::Android,
            system_fonts: vec![
                SystemFontInfo {
                    path: "/system/fonts/Roboto-Regular.ttf".to_string(),
                    file_name: "Roboto-Regular.ttf".to_string(),
                    families: vec!["Roboto".to_string(), "roboto".to_string()],
                    is_latin_fallback: true,
                },
                SystemFontInfo {
                    path: "/system/fonts/NotoSansCJK-Regular.ttc".to_string(),
                    file_name: "NotoSansCJK-Regular.ttc".to_string(),
                    families: vec![
                        "Noto Sans CJK JP".to_string(),
                        "Noto Sans CJK SC".to_string(),
                        "Noto Sans CJK JP".to_string(),
                    ],
                    is_latin_fallback: false,
                },
                SystemFontInfo {
                    path: "/system/fonts/NotoSansMonoCJK-Regular.ttc".to_string(),
                    file_name: "NotoSansMonoCJK-Regular.ttc".to_string(),
                    families: vec![
                        "Noto Sans Mono CJK JP".to_string(),
                        "Noto Sans Mono CJK SC".to_string(),
                    ],
                    is_latin_fallback: false,
                },
            ],
            ..DeviceCaps::default()
        };

        let out = plan_fonts_and_drivers(
            &minimal_facts(),
            &GameSettings::default(),
            &caps,
            TextLocale::JapaneseShiftJis,
        );

        let font_entries: Vec<(&str, &str)> = out
            .registry
            .iter()
            .filter(|e| e.path == FONTS_REG_PATH)
            .map(|e| match &e.value {
                RegistryValue::String(v) => (e.name.as_str(), v.as_str()),
                other => panic!("unexpected registry value type: {other:?}"),
            })
            .collect();

        assert_eq!(
            font_entries,
            vec![
                ("Noto Sans CJK JP (TrueType)", "umeshu_cjk.ttc"),
                ("Noto Sans CJK SC (TrueType)", "umeshu_cjk.ttc"),
                ("Roboto (TrueType)", "umeshu_latin.ttf"),
                ("Noto Sans Mono CJK JP (TrueType)", "umeshu_mono.ttc"),
                ("Noto Sans Mono CJK SC (TrueType)", "umeshu_mono.ttc"),
            ]
        );
    }

    #[test]
    fn falls_back_to_file_stem_when_system_font_families_empty() {
        let caps = DeviceCaps {
            platform: Platform::Android,
            system_fonts: vec![
                SystemFontInfo {
                    path: "/system/fonts/DroidSansFallback.ttf".to_string(),
                    file_name: "DroidSansFallback.ttf".to_string(),
                    families: vec![],
                    is_latin_fallback: false,
                },
                SystemFontInfo {
                    path: "/system/fonts/Roboto-Regular.ttf".to_string(),
                    file_name: "Roboto-Regular.ttf".to_string(),
                    families: vec!["   ".to_string()],
                    is_latin_fallback: true,
                },
            ],
            ..DeviceCaps::default()
        };

        let out = plan_fonts_and_drivers(
            &minimal_facts(),
            &GameSettings::default(),
            &caps,
            TextLocale::SimplifiedChineseGbk,
        );

        let font_entries: Vec<(&str, &str)> = out
            .registry
            .iter()
            .filter(|e| e.path == FONTS_REG_PATH)
            .map(|e| match &e.value {
                RegistryValue::String(v) => (e.name.as_str(), v.as_str()),
                other => panic!("unexpected registry value type: {other:?}"),
            })
            .collect();

        assert_eq!(
            font_entries,
            vec![
                ("DroidSansFallback (TrueType)", "umeshu_cjk.ttc"),
                ("Roboto-Regular (TrueType)", "umeshu_latin.ttf"),
            ]
        );
    }
}
