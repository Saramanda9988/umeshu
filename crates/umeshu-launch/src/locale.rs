//! 文本区域编码与 Wine 环境变量配置。

use std::collections::BTreeMap;
use umeshu_profile::{GameFacts, GameSettings, TextLocale};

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
