//! 字体暂存、注册表映射、字形平滑与 Wine 驱动注册表规划。

use crate::{
    DeviceCaps, Platform, RegistryEntry, RegistryValue, StageFile, StageMode, SystemFontInfo,
};
use std::collections::{BTreeMap, HashSet};
use umeshu_profile::{AudioDriver, FontSmoothing, GameFacts, GameSettings, TextLocale};

const FONT_REG_ROOT: &str =
    r"HKEY_LOCAL_MACHINE\Software\Microsoft\Windows NT\CurrentVersion";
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
];

const EXTRA_LINK_ALIASES: &[&str] = &["Roboto", "DejaVu Sans", "Liberation Sans"];

/// 字体与 Wine 驱动规划输出。
pub(crate) struct FontPlanOutput {
    pub stage_files: Vec<StageFile>,
    pub registry: Vec<RegistryEntry>,
    pub font_stamp_key: String,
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
    stage_bundled_fonts(&facts.bundled_fonts, &mut stage_files);

    // 2. 系统 CJK / Latin 字体选择与注册表 FontSubstitutes / FontLink
    let (cjk, latin) = select_system_fonts(&caps.system_fonts);
    let mut substitutions: Vec<(String, String)> = Vec::new();

    if let Some(cjk_font) = cjk {
        let cjk_ext = font_extension(&cjk_font.file_name);
        let cjk_target_file = format!("umeshu_cjk.{cjk_ext}");
        stage_files.push(StageFile {
            asset_id: format!("system_font:{}", cjk_font.path),
            target_in_prefix: format!("drive_c/windows/Fonts/{cjk_target_file}"),
            mode: StageMode::SymlinkOrCopy,
            optional: true,
        });

        if let Some(latin_font) = latin
            && latin_font.path != cjk_font.path
        {
            let latin_ext = font_extension(&latin_font.file_name);
            stage_files.push(StageFile {
                asset_id: format!("system_font:{}", latin_font.path),
                target_in_prefix: format!("drive_c/windows/Fonts/umeshu_latin.{latin_ext}"),
                mode: StageMode::SymlinkOrCopy,
                optional: true,
            });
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

        for alias in UI_ALIASES.iter().chain(EXTRA_LINK_ALIASES.iter()) {
            registry.push(RegistryEntry {
                path: FONT_LINK_PATH.to_string(),
                name: (*alias).to_string(),
                value: RegistryValue::MultiSz(default_links.clone()),
            });
        }
        for alias in JP_ALIASES {
            registry.push(RegistryEntry {
                path: FONT_LINK_PATH.to_string(),
                name: (*alias).to_string(),
                value: RegistryValue::MultiSz(jp_links.clone()),
            });
        }
        for alias in SC_ALIASES {
            registry.push(RegistryEntry {
                path: FONT_LINK_PATH.to_string(),
                name: (*alias).to_string(),
                value: RegistryValue::MultiSz(sc_links.clone()),
            });
        }
        for alias in TC_ALIASES {
            registry.push(RegistryEntry {
                path: FONT_LINK_PATH.to_string(),
                name: (*alias).to_string(),
                value: RegistryValue::MultiSz(tc_links.clone()),
            });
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
    crate::locale::plan_timezone_registry(locale, &mut registry);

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
        Platform::Linux | Platform::Macos => {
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

    let font_stamp_key = build_font_stamp_key(
        caps.platform,
        locale,
        cjk.map(|f| f.path.as_str()),
        latin.map(|f| f.path.as_str()),
        settings.font_smoothing,
        settings.audio_driver,
        &settings.font_map,
    );

    FontPlanOutput {
        stage_files,
        registry,
        font_stamp_key,
    }
}

fn plan_font_assoc_charset(locale: TextLocale, out: &mut Vec<RegistryEntry>) {
    let (ansi, oem) = match locale {
        TextLocale::SimplifiedChineseGbk | TextLocale::TraditionalChineseBig5 => ("YES", "YES"),
        TextLocale::JapaneseShiftJis => ("NO", "NO"),
        // UTF-8 游戏（如 Unity / 现代应用）走 Unicode 路径，不强行写入 DBCS 字体关联。
        TextLocale::Utf8 => return,
    };

    for (name, val) in [("ANSI(00)", ansi), ("OEM(FF)", oem), ("SYMBOL(02)", "NO")] {
        out.push(RegistryEntry {
            path: FONT_ASSOC_CHARSET_PATH.to_string(),
            name: name.to_string(),
            value: RegistryValue::String(val.to_string()),
        });
    }
}

fn stage_bundled_fonts(bundled_fonts: &[String], out: &mut Vec<StageFile>) {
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
        out.push(StageFile {
            asset_id: format!("game_font:{rel_path}"),
            target_in_prefix: format!("drive_c/windows/Fonts/{target_name}"),
            mode: StageMode::SymlinkOrCopy,
            optional: true,
        });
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

fn build_font_stamp_key(
    platform: Platform,
    locale: TextLocale,
    cjk_path: Option<&str>,
    latin_path: Option<&str>,
    smoothing: FontSmoothing,
    audio: AudioDriver,
    font_map: &BTreeMap<String, String>,
) -> String {
    let platform_str = match platform {
        Platform::Android => "android",
        Platform::Linux => "linux",
        Platform::Macos => "macos",
    };
    let smooth_str = match smoothing {
        FontSmoothing::Game => "game",
        FontSmoothing::On => "on",
        FontSmoothing::Off => "off",
    };
    let audio_str = match audio {
        AudioDriver::Auto => "auto",
        AudioDriver::AAudio => "aaudio",
        AudioDriver::Disabled => "disabled",
    };
    let mut key = format!(
        "v4|platform={platform_str}|locale={}|cjk={}|latin={}|smooth={smooth_str}|audio={audio_str}",
        locale.as_str(),
        cjk_path.unwrap_or("none"),
        latin_path.unwrap_or("none"),
    );
    if !font_map.is_empty() {
        key.push_str("|map=");
        for (idx, (alias, target)) in font_map.iter().enumerate() {
            if idx > 0 {
                key.push(',');
            }
            key.push_str(alias);
            key.push('=');
            key.push_str(target);
        }
    }
    key
}
