//! Wine font staging, GDI substitutions, DirectWrite replacements, `FontLink\SystemLink`,
//! `FontAssoc\Associated Charset`, and `FontSmoothing` planning.

use crate::catalog::{
    EXTRA_LINK_ALIASES, JP_ALIASES, LATIN_ALIASES, MONO_REGION_ALIASES, SC_ALIASES, TC_ALIASES,
    UI_ALIASES, cjk_staged_file_name, font_extension, pick_family, sanitize_font_stem,
    select_system_fonts,
};
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, HashSet};
use umeshu_profile::{FontSmoothing, TextLocale};

/// Stamp schema version prefix bumped whenever font staging/registry format changes.
pub const FONT_STAMP_VERSION: &str = "v6";

/// Root Windows NT `CurrentVersion` registry key for font tables.
pub const FONT_REG_ROOT: &str = r"HKEY_LOCAL_MACHINE\Software\Microsoft\Windows NT\CurrentVersion";
/// Installed font filename registration key.
pub const FONTS_REG_PATH: &str =
    r"HKEY_LOCAL_MACHINE\Software\Microsoft\Windows NT\CurrentVersion\Fonts";
/// GDI font substitution table key.
pub const FONT_SUBSTITUTES_PATH: &str =
    r"HKEY_LOCAL_MACHINE\Software\Microsoft\Windows NT\CurrentVersion\FontSubstitutes";
const FONT_REPLACEMENTS_PATH: &str = r"HKEY_CURRENT_USER\Software\Wine\Fonts\Replacements";
/// GDI font linking fallback chain key.
pub const FONT_LINK_PATH: &str =
    r"HKEY_LOCAL_MACHINE\Software\Microsoft\Windows NT\CurrentVersion\FontLink\SystemLink";
/// Associated DBCS/ANSI/OEM charset key.
pub const FONT_ASSOC_CHARSET_PATH: &str =
    r"HKEY_LOCAL_MACHINE\System\CurrentControlSet\Control\FontAssoc\Associated Charset";
/// Per-user Desktop font smoothing key.
pub const DESKTOP_REG_PATH: &str = r"HKEY_CURRENT_USER\Control Panel\Desktop";

/// 宿主系统字体探测条目。
#[derive(Debug, Clone, PartialEq, Eq, Default, Serialize, Deserialize)]
#[serde(default)]
pub struct SystemFontInfo {
    /// 字体文件在宿主上的绝对路径（例如 `/system/fonts/NotoSansCJK-Regular.ttc`）。
    pub path: String,
    /// 字体文件名（例如 `NotoSansCJK-Regular.ttc`）。
    pub file_name: String,
    /// 从字体 `name` 表提取出的族名列表。
    pub families: Vec<String>,
    /// 是否作为拉丁辅助字体（如 `Roboto-Regular.ttf`）。
    pub is_latin_fallback: bool,
}

/// Planned font file to stage into `drive_c/windows/Fonts/`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FontStageFile {
    /// Asset identifier (`game_font:<rel>` or `system_font:<abs>`).
    pub asset_id: String,
    /// Target path inside the Wine prefix.
    pub target_in_prefix: String,
    /// Whether staging failure can be ignored.
    pub optional: bool,
}

/// Registry value emitted by [`plan_fonts`].
#[derive(Debug, Clone, PartialEq, Eq, Hash)]
pub enum FontRegistryValue {
    /// `REG_SZ` string value.
    String(String),
    /// `REG_DWORD` 32-bit unsigned value.
    Dword(u32),
    /// `REG_MULTI_SZ` string list value.
    MultiSz(Vec<String>),
}

/// Registry entry emitted by [`plan_fonts`].
#[derive(Debug, Clone, PartialEq, Eq, Hash)]
pub struct FontRegistryEntry {
    /// Full Wine registry key path.
    pub path: String,
    /// Value name.
    pub name: String,
    /// Typed value payload.
    pub value: FontRegistryValue,
}

/// Inputs for [`plan_fonts`].
pub struct FontPlanInput<'a> {
    /// Game-bundled font files relative to the game directory.
    pub bundled_fonts: &'a [String],
    /// Probed host system fonts.
    pub system_fonts: &'a [SystemFontInfo],
    /// Effective game text locale.
    pub locale: TextLocale,
    /// User-configured font smoothing override.
    pub font_smoothing: FontSmoothing,
    /// User-configured `alias -> target` font substitution overrides.
    pub font_map: &'a BTreeMap<String, String>,
}

/// Font staging and registry planning output.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct FontPlan {
    /// Font assets to stage into `drive_c/windows/Fonts/`.
    pub stage_files: Vec<FontStageFile>,
    /// Wine registry entries for fonts, substitutions, linking, charset, and smoothing.
    pub registry: Vec<FontRegistryEntry>,
}

/// Plan bundled/system font staging and all font-related Wine registry entries.
pub fn plan_fonts(input: FontPlanInput<'_>) -> FontPlan {
    let mut stage_files = Vec::new();
    let mut registry = Vec::new();

    // 1. 随包游戏字体暂存到 drive_c/windows/Fonts/umeshu_game_<idx>_<stem>.<ext>
    stage_bundled_fonts(input.bundled_fonts, &mut stage_files, &mut registry);

    // 2. 系统 CJK / Latin / Mono 字体选择与注册表 FontSubstitutes / FontLink
    let (cjk, latin) = select_system_fonts(input.system_fonts);
    let mut substitutions: Vec<(String, String)> = Vec::new();

    if let Some(cjk_font) = cjk {
        let mut registered_system_fonts = HashSet::new();
        let cjk_target_file = cjk_staged_file_name(&cjk_font.file_name);
        stage_files.push(FontStageFile {
            asset_id: format!("system_font:{}", cjk_font.path),
            target_in_prefix: format!("drive_c/windows/Fonts/{cjk_target_file}"),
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
            stage_files.push(FontStageFile {
                asset_id: format!("system_font:{}", latin_font.path),
                target_in_prefix: format!("drive_c/windows/Fonts/{latin_target_file}"),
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
        let ui_family = match input.locale {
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
        if let Some(font) = input.system_fonts.iter().find(|f| {
            !f.is_latin_fallback
                && (is_mono(&f.file_name) || f.families.iter().any(|name| is_mono(name)))
        }) {
            if font.path != cjk_font.path && latin.is_none_or(|f| f.path != font.path) {
                let mono_target_file = format!("umeshu_mono.{}", font_extension(&font.file_name));
                stage_files.push(FontStageFile {
                    asset_id: format!("system_font:{}", font.path),
                    target_in_prefix: format!("drive_c/windows/Fonts/{mono_target_file}"),
                    optional: true,
                });
                register_system_font(
                    font,
                    &mono_target_file,
                    &mut registered_system_fonts,
                    &mut registry,
                );
            }
            for &(region, aliases) in MONO_REGION_ALIASES {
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

        register_substitutions(input.font_map, &mut substitutions, &mut registry);

        let default_families = match input.locale {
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
                registry.push(FontRegistryEntry {
                    path: FONT_LINK_PATH.into(),
                    name: name.into(),
                    value: FontRegistryValue::MultiSz(links.to_vec()),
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
    } else if !input.font_map.is_empty() {
        register_substitutions(input.font_map, &mut substitutions, &mut registry);
    }

    // 3. FontAssoc\Associated Charset（不依赖系统 CJK 字体探测）
    plan_font_assoc_charset(input.locale, &mut registry);

    // 4. 字形平滑设置
    match input.font_smoothing {
        FontSmoothing::Game => {}
        FontSmoothing::On => {
            registry.push(FontRegistryEntry {
                path: DESKTOP_REG_PATH.to_string(),
                name: "FontSmoothing".to_string(),
                value: FontRegistryValue::String("2".to_string()),
            });
            registry.push(FontRegistryEntry {
                path: DESKTOP_REG_PATH.to_string(),
                name: "FontSmoothingType".to_string(),
                value: FontRegistryValue::Dword(2),
            });
        }
        FontSmoothing::Off => {
            registry.push(FontRegistryEntry {
                path: DESKTOP_REG_PATH.to_string(),
                name: "FontSmoothing".to_string(),
                value: FontRegistryValue::String("0".to_string()),
            });
            registry.push(FontRegistryEntry {
                path: DESKTOP_REG_PATH.to_string(),
                name: "FontSmoothingType".to_string(),
                value: FontRegistryValue::Dword(0),
            });
        }
    }

    debug_assert!(FONT_SUBSTITUTES_PATH.starts_with(FONT_REG_ROOT));

    FontPlan {
        stage_files,
        registry,
    }
}

fn plan_font_assoc_charset(locale: TextLocale, out: &mut Vec<FontRegistryEntry>) {
    let (ansi, oem) = match locale {
        TextLocale::SimplifiedChineseGbk | TextLocale::TraditionalChineseBig5 => ("YES", "YES"),
        TextLocale::JapaneseShiftJis | TextLocale::Utf8 => ("NO", "NO"),
    };

    for (name, val) in [("ANSI(00)", ansi), ("OEM(FF)", oem), ("SYMBOL(02)", "NO")] {
        out.push(FontRegistryEntry {
            path: FONT_ASSOC_CHARSET_PATH.to_string(),
            name: name.to_string(),
            value: FontRegistryValue::String(val.to_string()),
        });
    }
}

fn stage_bundled_fonts(
    bundled_fonts: &[String],
    out: &mut Vec<FontStageFile>,
    registry: &mut Vec<FontRegistryEntry>,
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
        registry.push(FontRegistryEntry {
            path: FONTS_REG_PATH.to_string(),
            name: format!("{target_name} (TrueType)"),
            value: FontRegistryValue::String(target_name.clone()),
        });
        out.push(FontStageFile {
            asset_id: format!("game_font:{rel_path}"),
            target_in_prefix: format!("drive_c/windows/Fonts/{target_name}"),
            optional: true,
        });
    }
}

fn register_system_font(
    font: &SystemFontInfo,
    target_file: &str,
    registered: &mut HashSet<String>,
    registry: &mut Vec<FontRegistryEntry>,
) {
    let mut push_family = |raw_family: &str| {
        let family = raw_family.trim();
        if !family.is_empty() && registered.insert(family.to_lowercase()) {
            registry.push(FontRegistryEntry {
                path: FONTS_REG_PATH.to_string(),
                name: format!("{family} (TrueType)"),
                value: FontRegistryValue::String(target_file.to_string()),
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

fn upsert_pair(list: &mut Vec<(String, String)>, key: &str, value: &str) {
    if let Some((_, existing)) = list.iter_mut().find(|(k, _)| k == key) {
        *existing = value.to_string();
    } else {
        list.push((key.to_string(), value.to_string()));
    }
}

fn register_substitutions(
    font_map: &BTreeMap<String, String>,
    substitutions: &mut Vec<(String, String)>,
    registry: &mut Vec<FontRegistryEntry>,
) {
    for (alias, target) in font_map {
        let alias = alias.trim();
        let target = target.trim();
        if alias.is_empty() || target.is_empty() || target.eq_ignore_ascii_case("auto") {
            continue;
        }
        upsert_pair(substitutions, alias, target);
    }
    for path in [FONT_SUBSTITUTES_PATH, FONT_REPLACEMENTS_PATH] {
        for (alias, target) in substitutions.iter() {
            registry.push(FontRegistryEntry {
                path: path.into(),
                name: alias.clone(),
                value: FontRegistryValue::String(target.clone()),
            });
        }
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

#[cfg(test)]
mod tests {
    use super::*;

    fn matching_substitutions(plan: &FontPlan) -> Vec<(&str, &str)> {
        let mappings = |path: &str| {
            plan.registry
                .iter()
                .filter(|entry| entry.path == path)
                .map(|entry| match &entry.value {
                    FontRegistryValue::String(target) => (entry.name.as_str(), target.as_str()),
                    other => panic!("expected REG_SZ, got {other:?}"),
                })
                .collect::<Vec<_>>()
        };
        let gdi = mappings(FONT_SUBSTITUTES_PATH);
        assert_eq!(
            mappings(r"HKEY_CURRENT_USER\Software\Wine\Fonts\Replacements"),
            gdi
        );
        gdi
    }

    #[test]
    fn user_aliases_without_system_fonts_match_in_gdi_and_directwrite() {
        let out = plan_fonts(FontPlanInput {
            bundled_fonts: &[],
            system_fonts: &[],
            locale: TextLocale::Utf8,
            font_smoothing: FontSmoothing::Game,
            font_map: &BTreeMap::from([
                ("Verdana".into(), " Custom ".into()),
                ("Arial".into(), "Game Font".into()),
                ("System".into(), "auto".into()),
            ]),
        });
        assert_eq!(
            matching_substitutions(&out),
            [("Arial", "Game Font"), ("Verdana", "Custom")]
        );
    }

    #[test]
    fn registers_staged_cjk_latin_and_mono_system_fonts_in_hklm_fonts() {
        let system_fonts = vec![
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
        ];

        let out = plan_fonts(FontPlanInput {
            bundled_fonts: &[],
            system_fonts: &system_fonts,
            locale: TextLocale::JapaneseShiftJis,
            font_smoothing: FontSmoothing::Game,
            font_map: &BTreeMap::from([("MS Gothic".into(), "Custom Gothic".into())]),
        });

        let aliases = matching_substitutions(&out);
        assert!(aliases.contains(&("MS PGothic", "Noto Sans CJK JP")));
        assert!(aliases.contains(&("Verdana", "Roboto")));
        assert!(aliases.contains(&("SimSun", "Noto Sans Mono CJK SC")));
        assert!(aliases.contains(&("MS Gothic", "Custom Gothic")));
        assert_eq!(
            aliases
                .iter()
                .filter(|(name, _)| *name == "MS Gothic")
                .count(),
            1
        );

        let font_entries: Vec<(&str, &str)> = out
            .registry
            .iter()
            .filter(|e| e.path == FONTS_REG_PATH)
            .map(|e| match &e.value {
                FontRegistryValue::String(v) => (e.name.as_str(), v.as_str()),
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
        let system_fonts = vec![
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
        ];

        let out = plan_fonts(FontPlanInput {
            bundled_fonts: &[],
            system_fonts: &system_fonts,
            locale: TextLocale::SimplifiedChineseGbk,
            font_smoothing: FontSmoothing::Game,
            font_map: &BTreeMap::new(),
        });

        let font_entries: Vec<(&str, &str)> = out
            .registry
            .iter()
            .filter(|e| e.path == FONTS_REG_PATH)
            .map(|e| match &e.value {
                FontRegistryValue::String(v) => (e.name.as_str(), v.as_str()),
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
