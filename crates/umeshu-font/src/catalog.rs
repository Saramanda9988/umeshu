//! Single source of truth for Windows, Unity, and Visual Novel hardcoded font
//! alias mappings and regional CJK face matching.

use crate::plan::SystemFontInfo;
use crate::sfnt::{BIG5, Coverage, GBK, JIS, ParsedFace};
use std::collections::HashSet;

/// Regional CJK / UI glyph shaping preference for a synthesized alias face.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum AliasRegion {
    /// Simplified Chinese glyph forms (also default fallback for neutral UI fonts).
    Sc,
    /// Japanese glyph forms (Shift-JIS / JIS visual novels).
    Jp,
    /// Traditional Chinese glyph forms (Big5 / Hong Kong).
    Tc,
    /// Korean glyph forms.
    Kr,
}

/// A hardcoded Windows/engine family name synthesized as a lightweight virtual
/// face inside `umeshu_cjk.ttc` whenever absent from the host system font.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub struct CompatAlias {
    /// Exact family name matched by FreeType (`face->family_name`) or DirectWrite.
    pub family: &'static str,
    /// Preferred regional CJK face to share glyph tables from.
    pub region: AliasRegion,
}

/// Preferred host CJK font filenames in descending priority order.
pub const PREFERRED_CJK_FONTS: &[&str] = &[
    "NotoSansCJK-Regular.ttc",
    "NotoSerifCJK-Regular.ttc",
    "DroidSansFallback.ttf",
];

/// Japanese Windows font aliases registered in Wine `FontSubstitutes` and `FontLink`.
pub const JP_ALIASES: &[&str] = &[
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

/// Simplified Chinese Windows font aliases registered in Wine `FontSubstitutes` and `FontLink`.
pub const SC_ALIASES: &[&str] = &[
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

/// Traditional Chinese Windows font aliases registered in Wine `FontSubstitutes` and `FontLink`.
pub const TC_ALIASES: &[&str] = &[
    "MingLiU",
    "PMingLiU",
    "Microsoft JhengHei",
    "細明體",
    "新細明體",
    "微軟正黑體",
];

/// Windows UI and cross-locale fallback font aliases.
pub const UI_ALIASES: &[&str] = &[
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

/// Western Latin Windows font aliases mapped to the host Latin fallback font when available.
pub const LATIN_ALIASES: &[&str] = &["Courier New", "Times New Roman", "Verdana"];

/// Additional system font families linked to CJK fallback via `FontLink\SystemLink`.
pub const EXTRA_LINK_ALIASES: &[&str] = &["Roboto", "DejaVu Sans", "Liberation Sans"];

/// Fixed-width CJK aliases routed to a host monospace CJK font when present.
pub const MONO_REGION_ALIASES: &[(&str, &[&str])] = &[
    ("SC", &["SimSun", "NSimSun", "宋体", "新宋体"]),
    (
        "JP",
        &["MS Gothic", "MS Mincho", "ＭＳ ゴシック", "ＭＳ 明朝"],
    ),
    ("TC", &["MingLiU", "細明體"]),
];

/// Windows / Unity / Visual Novel hardcoded family names synthesized as
/// lightweight virtual faces in `umeshu_cjk.ttc` for engines (such as Unity
/// `UnityPlayer.dll` and DirectWrite/FreeType loaders) that bypass Wine's
/// `FontSubstitutes` registry and scan `C:\Windows\Fonts\*.{ttf,ttc,otf}` directly.
pub const COMPAT_TTC_ALIASES: &[CompatAlias] = &[
    CompatAlias {
        family: "Arial",
        region: AliasRegion::Sc,
    },
    CompatAlias {
        family: "Arial Unicode MS",
        region: AliasRegion::Sc,
    },
    CompatAlias {
        family: "Microsoft Sans Serif",
        region: AliasRegion::Sc,
    },
    CompatAlias {
        family: "Microsoft YaHei",
        region: AliasRegion::Sc,
    },
    CompatAlias {
        family: "SimSun",
        region: AliasRegion::Sc,
    },
    CompatAlias {
        family: "SimHei",
        region: AliasRegion::Sc,
    },
    CompatAlias {
        family: "MS Gothic",
        region: AliasRegion::Jp,
    },
    CompatAlias {
        family: "MS PGothic",
        region: AliasRegion::Jp,
    },
    CompatAlias {
        family: "MS UI Gothic",
        region: AliasRegion::Jp,
    },
    CompatAlias {
        family: "Meiryo",
        region: AliasRegion::Jp,
    },
    CompatAlias {
        family: "Yu Gothic",
        region: AliasRegion::Jp,
    },
    CompatAlias {
        family: "Microsoft JhengHei",
        region: AliasRegion::Tc,
    },
    CompatAlias {
        family: "MingLiU",
        region: AliasRegion::Tc,
    },
    CompatAlias {
        family: "Malgun Gothic",
        region: AliasRegion::Kr,
    },
    CompatAlias {
        family: "Gulim",
        region: AliasRegion::Kr,
    },
    CompatAlias {
        family: "Tahoma",
        region: AliasRegion::Sc,
    },
    CompatAlias {
        family: "Segoe UI",
        region: AliasRegion::Sc,
    },
    CompatAlias {
        family: "Nirmala UI",
        region: AliasRegion::Sc,
    },
];

/// Select the primary CJK font and optional Latin fallback font from probed host fonts.
pub fn select_system_fonts(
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

/// Extract a lowercase font filename extension, defaulting to `"ttf"`.
pub fn font_extension(file_name: &str) -> String {
    file_name
        .rsplit_once('.')
        .map(|(_, ext)| ext.to_ascii_lowercase())
        .filter(|ext| !ext.is_empty())
        .unwrap_or_else(|| "ttf".to_string())
}

/// Target filename inside `drive_c/windows/Fonts/` for the primary staged CJK font.
///
/// SFNT/TTC sources (`ttf`, `otf`, `ttc`) are always staged as `umeshu_cjk.ttc`
/// so [`crate::ttc::ensure_compat_cjk_ttc`] can wrap single-face fonts or extend
/// collections into a valid TrueType Collection with virtual Windows aliases.
pub fn cjk_staged_file_name(source_file_name: &str) -> String {
    let ext = font_extension(source_file_name);
    if matches!(ext.as_str(), "ttf" | "otf" | "ttc") {
        "umeshu_cjk.ttc".to_string()
    } else {
        format!("umeshu_cjk.{ext}")
    }
}

/// Pick the best matching family name from `font`, preferring `preferred` candidates.
pub fn pick_family(font: &SystemFontInfo, preferred: &[&str]) -> String {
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

/// Sanitize a bundled game font stem into a safe ASCII filename fragment.
pub fn sanitize_font_stem(raw: &str) -> String {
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

/// Determine whether a lowercase family name matches `region`.
pub fn matches_region(family_lower: &str, region: AliasRegion) -> bool {
    match region {
        AliasRegion::Sc => {
            family_lower.ends_with(" sc")
                || family_lower.contains(" sc ")
                || family_lower.contains("hans")
                || family_lower.contains("simplified")
                || family_lower.contains("yahei")
                || family_lower.contains("simsun")
                || family_lower.contains("simhei")
                || family_lower.contains("heiti sc")
                || family_lower.contains("pingfang sc")
        }
        AliasRegion::Jp => {
            family_lower.ends_with(" jp")
                || family_lower.contains(" jp ")
                || family_lower.contains("hiragino")
                || family_lower.contains("gothic")
                || family_lower.contains("mincho")
                || family_lower.contains("meiryo")
                || family_lower.contains("japanese")
        }
        AliasRegion::Tc => {
            family_lower.ends_with(" tc")
                || family_lower.contains(" tc ")
                || family_lower.ends_with(" hk")
                || family_lower.contains(" hk ")
                || family_lower.contains("hant")
                || family_lower.contains("traditional")
                || family_lower.contains("jhenghei")
                || family_lower.contains("mingliu")
                || family_lower.contains("pingfang tc")
        }
        AliasRegion::Kr => {
            family_lower.ends_with(" kr")
                || family_lower.contains(" kr ")
                || family_lower.contains("korean")
                || family_lower.contains("hangul")
                || family_lower.contains("malgun")
                || family_lower.contains("gulim")
        }
    }
}

/// Pick the best source face index in `faces` to back an alias in `region`.
pub fn pick_template_face(faces: &[ParsedFace], region: AliasRegion) -> usize {
    pick_with_coverage(faces, &[], region, false)
}

impl AliasRegion {
    pub(crate) fn page(self) -> u32 {
        match self {
            Self::Jp => JIS,
            Self::Sc => GBK,
            Self::Tc => BIG5,
            Self::Kr => 0,
        }
    }
}

fn pick_with_coverage(
    faces: &[ParsedFace],
    coverage: &[Coverage],
    region: AliasRegion,
    mono: bool,
) -> usize {
    let bit = region.page();
    let order: &[AliasRegion] = match region {
        AliasRegion::Sc => &[AliasRegion::Sc, AliasRegion::Jp],
        AliasRegion::Jp => &[AliasRegion::Jp, AliasRegion::Sc],
        AliasRegion::Tc => &[AliasRegion::Tc, AliasRegion::Sc, AliasRegion::Jp],
        AliasRegion::Kr => &[AliasRegion::Kr, AliasRegion::Sc, AliasRegion::Jp],
    };
    faces
        .iter()
        .enumerate()
        .min_by_key(|(i, face)| {
            let name = face
                .family_name
                .as_deref()
                .unwrap_or_default()
                .to_ascii_lowercase();
            let (mapped, declared) = coverage.get(*i).map_or((false, false), |c| {
                (c.glyphs & bit != 0, c.pages[0] & bit != 0)
            });
            let rank = order
                .iter()
                .position(|&r| matches_region(&name, r))
                .unwrap_or(order.len());
            (!mapped, !declared, rank, mono != name.contains("mono"))
        })
        .map_or(0, |(i, _)| i)
}

/// Return the missing [`COMPAT_TTC_ALIASES`] entries paired with their template face index.
pub fn select_missing_compat_aliases(faces: &[ParsedFace]) -> Vec<(&'static str, usize)> {
    missing_with_coverage(faces, &[])
        .into_iter()
        .map(|(entry, i)| (entry.family, i))
        .collect()
}

pub(crate) fn missing_with_coverage(
    faces: &[ParsedFace],
    coverage: &[Coverage],
) -> Vec<(CompatAlias, usize)> {
    let existing: HashSet<String> = faces
        .iter()
        .filter_map(|f| f.family_name.as_deref())
        .map(|name| name.trim().to_ascii_lowercase())
        .collect();

    COMPAT_TTC_ALIASES
        .iter()
        .filter(|entry| !existing.contains(&entry.family.to_ascii_lowercase()))
        .map(|entry| {
            let mono = MONO_REGION_ALIASES
                .iter()
                .any(|(_, names)| names.contains(&entry.family));
            (
                *entry,
                pick_with_coverage(faces, coverage, entry.region, mono),
            )
        })
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn glyphs_then_page_then_region_determine_source() {
        let faces = ["Noto Sans CJK JP", "Fallback"].map(|name| ParsedFace {
            family_name: Some(name.into()),
            tables: vec![],
            sfnt_version: crate::sfnt::SFNT_TRUETYPE,
        });
        let mut coverage = [Coverage::default(), Coverage::default()];
        coverage[0].glyphs = JIS;
        coverage[1].pages[0] = JIS;
        assert_eq!(
            pick_with_coverage(&faces, &coverage, AliasRegion::Jp, false),
            0
        );
        coverage[1].glyphs = JIS;
        assert_eq!(
            pick_with_coverage(&faces, &coverage, AliasRegion::Jp, false),
            1
        );
        coverage[0].pages[0] = JIS;
        assert_eq!(
            pick_with_coverage(&faces, &coverage, AliasRegion::Jp, false),
            0
        );
    }
}
