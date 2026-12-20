//! 文本区域编码与 Wine 环境变量 / 时区注册表配置。

use crate::{RegistryEntry, RegistryValue};
use std::collections::BTreeMap;
use umeshu_profile::{GameFacts, GameSettings, TextLocale};

const TIMEZONE_INFO_REG_PATH: &str =
    r"HKEY_LOCAL_MACHINE\System\CurrentControlSet\Control\TimeZoneInformation";

/// 解析生效的文本区域设置（用户覆盖优先于目录识别结果）。
#[must_use]
pub fn resolve_locale(facts: &GameFacts, settings: &GameSettings) -> TextLocale {
    settings.text_locale.unwrap_or(facts.detected_locale)
}

/// 将区域编码对应的 `LC_ALL` 与 `LANG` 写入 Wine 环境变量表。
pub fn apply_locale_env(locale: TextLocale, env: &mut BTreeMap<String, String>) {
    let lc_all = locale.wine_lc_all();
    env.insert("LC_ALL".to_string(), lc_all.to_string());
    env.insert("LANG".to_string(), lc_all.to_string());
}

/// 按生效区域写入 `TimeZoneInformation` 注册表项（参考 Hitode PR #440）。
///
/// `TextLocale::Utf8` 不覆盖时区，保留宿主/prefix 默认行为。
pub(crate) fn plan_timezone_registry(locale: TextLocale, out: &mut Vec<RegistryEntry>) {
    let (tz_name, bias_minutes) = match locale {
        TextLocale::JapaneseShiftJis => ("Tokyo Standard Time", -540i32),
        TextLocale::SimplifiedChineseGbk => ("China Standard Time", -480i32),
        TextLocale::TraditionalChineseBig5 => ("Taipei Standard Time", -480i32),
        TextLocale::Utf8 => return,
    };
    let bias = bias_minutes as u32;

    for (name, value) in [
        ("TimeZoneKeyName", RegistryValue::String(tz_name.to_string())),
        ("StandardName", RegistryValue::String(tz_name.to_string())),
        ("DaylightName", RegistryValue::String(tz_name.to_string())),
        ("Bias", RegistryValue::Dword(bias)),
        ("StandardBias", RegistryValue::Dword(0)),
        ("DaylightBias", RegistryValue::Dword(0)),
        ("ActiveTimeBias", RegistryValue::Dword(bias)),
    ] {
        out.push(RegistryEntry {
            path: TIMEZONE_INFO_REG_PATH.to_string(),
            name: name.to_string(),
            value,
        });
    }
}
