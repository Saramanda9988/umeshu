//! 字体规划适配（委托 [`umeshu_font`]）与 Wine 区域/驱动注册表规划。

use crate::{DeviceCaps, Platform, RegistryEntry, RegistryValue, StageFile, StageMode};
use umeshu_font::{FontPlanInput, FontRegistryValue};
use umeshu_profile::{AudioDriver, GameFacts, GameSettings, TextLocale};

const WINE_DRIVERS_REG_PATH: &str = r"HKEY_CURRENT_USER\Software\Wine\Drivers";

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
    let font_plan = umeshu_font::plan_fonts(FontPlanInput {
        bundled_fonts: &facts.bundled_fonts,
        system_fonts: &caps.system_fonts,
        locale,
        font_smoothing: settings.font_smoothing,
        font_map: &settings.font_map,
    });

    let stage_files = font_plan
        .stage_files
        .into_iter()
        .map(|entry| StageFile {
            asset_id: entry.asset_id,
            target_in_prefix: entry.target_in_prefix,
            mode: StageMode::SymlinkOrCopy,
            optional: entry.optional,
        })
        .collect();

    let mut registry: Vec<RegistryEntry> = font_plan
        .registry
        .into_iter()
        .map(|entry| RegistryEntry {
            path: entry.path,
            name: entry.name,
            value: match entry.value {
                FontRegistryValue::String(s) => RegistryValue::String(s),
                FontRegistryValue::Dword(v) => RegistryValue::Dword(v),
                FontRegistryValue::MultiSz(v) => RegistryValue::MultiSz(v),
            },
        })
        .collect();

    // 区域与时区注册表（不依赖系统字体探测）
    crate::locale::plan_locale_registry(locale, &mut registry);

    // Wine 图形与音频驱动注册表项
    plan_wine_drivers(caps.platform, settings.audio_driver, &mut registry);

    FontPlanOutput {
        stage_files,
        registry,
    }
}

fn plan_wine_drivers(
    platform: Platform,
    audio_driver: AudioDriver,
    registry: &mut Vec<RegistryEntry>,
) {
    match platform {
        Platform::Android => {
            let audio_val = match audio_driver {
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
            if audio_driver == AudioDriver::Disabled {
                registry.push(RegistryEntry {
                    path: WINE_DRIVERS_REG_PATH.to_string(),
                    name: "Audio".to_string(),
                    value: RegistryValue::String(String::new()),
                });
            }
        }
    }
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
    format!("{}|{:016x}", umeshu_font::FONT_STAMP_VERSION, hash.finish())
}
