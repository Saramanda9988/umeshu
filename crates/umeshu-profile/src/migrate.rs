//! 旧版 `LaunchProfile` JSON 与 v1 配置格式之间的迁移逻辑。

use crate::detect::{COMMON_HOOK_PROXY_DLLS, recommended_graphics_for};
use crate::types::{
    BundledConfigs, EngineKind, ExecutableArch, ExecutableCandidate, GameFacts, GameSettings,
    GraphicsOverride, GraphicsPath, MigratedProfile, PROFILE_SCHEMA_VERSION, ProfileError,
    TextLocale, TriState,
};
use serde::Deserialize;
use serde_json::Value;
use std::collections::BTreeMap;

#[derive(Debug, Deserialize)]
struct LegacyDllOverride {
    dll: String,
    mode: String,
}

#[derive(Debug, Deserialize)]
struct LegacyLaunchProfile {
    executable: String,
    #[serde(default)]
    arch: Option<ExecutableArch>,
    #[serde(default)]
    engine: Option<EngineKind>,
    #[serde(default)]
    engine_version: Option<String>,
    #[serde(default)]
    archive_formats: Vec<String>,
    #[serde(default)]
    locale: Option<TextLocale>,
    #[serde(default)]
    graphics: Option<GraphicsPath>,
    #[serde(default)]
    dxmt_conf_overrides: BTreeMap<String, String>,
    #[serde(default)]
    dll_overrides: Vec<LegacyDllOverride>,
    #[serde(default)]
    winedlloverrides: Option<String>,
    #[serde(default)]
    extra_args: Vec<String>,
    #[serde(default)]
    fex_tso_enabled: Option<bool>,
    #[serde(default)]
    #[allow(dead_code)]
    busy_wait_throttle: Option<bool>,
    #[serde(default)]
    prefer_turnip_driver: Option<bool>,
}

/// 将旧版无版本号 `LaunchProfile` JSON（或已是 v1 格式的 JSON）迁移为 [`MigratedProfile`]。
///
/// 支持三种输入形态：
/// 1. 组合 v1 JSON（包含 `facts` 与可选 `settings` 字段）；
/// 2. 单独的 v1 [`GameFacts`] JSON（包含 `schema_version == 1` 与 `primary_executable`）；
/// 3. 旧版 `LaunchProfile` JSON（无 `schema_version`，包含 `executable`、`arch`、`engine` 等字段）。
///
/// 若任何对象声明了不支持的 `schema_version`（例如大于 [`PROFILE_SCHEMA_VERSION`] 或为 `0`），
/// 返回 [`ProfileError::UnsupportedSchemaVersion`]。
pub fn migrate_legacy_profile_json(json: &str) -> Result<MigratedProfile, ProfileError> {
    let value: Value =
        serde_json::from_str(json).map_err(|e| ProfileError::InvalidJson(e.to_string()))?;
    let Some(obj) = value.as_object() else {
        return Err(ProfileError::InvalidJson(
            "profile JSON root must be an object".to_string(),
        ));
    };

    if let Some(ver_val) = obj.get("schema_version") {
        let ver = parse_schema_version(ver_val)?;
        if ver != PROFILE_SCHEMA_VERSION {
            return Err(ProfileError::UnsupportedSchemaVersion(ver));
        }
    }

    // 形态 1：v1 组合格式 { "facts": ..., "settings": ... }
    if let Some(facts_val) = obj.get("facts") {
        check_nested_schema_version(facts_val)?;
        if let Some(settings_val) = obj.get("settings") {
            check_nested_schema_version(settings_val)?;
        }
        let migrated: MigratedProfile = serde_json::from_value(value)
            .map_err(|e| ProfileError::InvalidJson(e.to_string()))?;
        validate_schema_version(migrated.facts.schema_version)?;
        validate_schema_version(migrated.settings.schema_version)?;
        return Ok(migrated);
    }

    // 形态 2：单独的 v1 GameFacts JSON
    if obj.contains_key("primary_executable") {
        let facts: GameFacts = serde_json::from_value(value)
            .map_err(|e| ProfileError::InvalidJson(e.to_string()))?;
        validate_schema_version(facts.schema_version)?;
        return Ok(MigratedProfile {
            facts,
            settings: GameSettings::default(),
        });
    }

    // 形态 3：旧版无版本号 LaunchProfile JSON
    let legacy: LegacyLaunchProfile =
        serde_json::from_value(value).map_err(|e| ProfileError::InvalidJson(e.to_string()))?;
    migrate_legacy_struct(legacy)
}

fn parse_schema_version(val: &Value) -> Result<u32, ProfileError> {
    let Some(raw) = val.as_u64() else {
        return Err(ProfileError::InvalidJson(
            "schema_version must be an unsigned integer".to_string(),
        ));
    };
    u32::try_from(raw).map_err(|_| ProfileError::UnsupportedSchemaVersion(u32::MAX))
}

fn validate_schema_version(ver: u32) -> Result<(), ProfileError> {
    if ver != PROFILE_SCHEMA_VERSION {
        return Err(ProfileError::UnsupportedSchemaVersion(ver));
    }
    Ok(())
}

fn check_nested_schema_version(val: &Value) -> Result<(), ProfileError> {
    if let Some(obj) = val.as_object()
        && let Some(ver_val) = obj.get("schema_version")
    {
        let ver = parse_schema_version(ver_val)?;
        validate_schema_version(ver)?;
    }
    Ok(())
}

fn migrate_legacy_struct(legacy: LegacyLaunchProfile) -> Result<MigratedProfile, ProfileError> {
    if legacy.executable.trim().is_empty() {
        return Err(ProfileError::InvalidProfile(
            "legacy executable path must not be empty".to_string(),
        ));
    }

    let arch = legacy.arch.unwrap_or(ExecutableArch::X86);
    let engine = legacy.engine.unwrap_or(EngineKind::GenericWindows);
    let locale = legacy.locale.unwrap_or(TextLocale::Utf8);
    let graphics = legacy
        .graphics
        .unwrap_or_else(|| recommended_graphics_for(engine, arch));

    let mut raw_overrides: BTreeMap<String, String> = BTreeMap::new();
    for item in &legacy.dll_overrides {
        let name = item.dll.trim().to_ascii_lowercase();
        let mode = item.mode.trim();
        if !name.is_empty() && !mode.is_empty() {
            raw_overrides.insert(name, normalize_legacy_mode(mode));
        }
    }
    if let Some(spec) = legacy.winedlloverrides.as_deref() {
        for entry in spec.split(';') {
            let Some((names_part, mode_part)) = entry.split_once('=') else {
                continue;
            };
            let mode = normalize_legacy_mode(mode_part.trim());
            if mode.is_empty() {
                continue;
            }
            for raw_name in names_part.split(',') {
                let name = raw_name.trim().to_ascii_lowercase();
                if !name.is_empty() {
                    raw_overrides.entry(name).or_insert_with(|| mode.clone());
                }
            }
        }
    }

    let mut proxy_dlls = Vec::new();
    let mut user_dll_overrides = BTreeMap::new();
    for (name, mode) in raw_overrides {
        if is_default_disabled(&name, &mode) || is_backend_dll(graphics, &name, &mode) {
            continue;
        }
        if COMMON_HOOK_PROXY_DLLS.contains(&name.as_str()) && mode == "n,b" {
            proxy_dlls.push(name.clone());
        }
        user_dll_overrides.insert(name, mode);
    }

    let default_fex_tso = !matches!(
        engine,
        EngineKind::Artemis | EngineKind::Kirikiri | EngineKind::Bgi | EngineKind::CatSystem2
    );
    let fex_tso = match legacy.fex_tso_enabled {
        Some(true) if !default_fex_tso => TriState::On,
        Some(false) if default_fex_tso => TriState::Off,
        _ => TriState::Auto,
    };

    // 旧版 detect_directory 始终将 prefer_turnip_driver 写为 false，
    // 因此仅在显式为 true 时升级为 TriState::On，避免错误禁用自动 Turnip。
    let turnip = if legacy.prefer_turnip_driver == Some(true) {
        TriState::On
    } else {
        TriState::Auto
    };

    let default_graphics = recommended_graphics_for(engine, arch);
    let graphics_override = if graphics != default_graphics {
        match graphics {
            GraphicsPath::GdiDirtySurface => GraphicsOverride::Gdi,
            GraphicsPath::CncDdraw => GraphicsOverride::CncDdraw,
            GraphicsPath::DxvkVulkan => GraphicsOverride::Dxvk,
            GraphicsPath::DxmtMetal => GraphicsOverride::Dxmt,
            GraphicsPath::OpenGlVulkan => GraphicsOverride::OpenGl,
        }
    } else {
        GraphicsOverride::Auto
    };

    let facts = GameFacts {
        schema_version: PROFILE_SCHEMA_VERSION,
        primary_executable: legacy.executable.clone(),
        executables: vec![ExecutableCandidate {
            rel_path: legacy.executable.clone(),
            arch: Some(arch),
            score: 0,
        }],
        arch,
        engine,
        engine_version: legacy.engine_version,
        archive_formats: legacy.archive_formats,
        detected_locale: locale,
        recommended_graphics: graphics,
        proxy_dlls,
        bundled_fonts: Vec::new(),
        bundled_configs: BundledConfigs::default(),
        missing_runtime_dlls: Vec::new(),
        disc_images: Vec::new(),
    };

    let settings = GameSettings {
        executable: Some(legacy.executable),
        text_locale: Some(locale),
        extra_args: legacy.extra_args,
        dll_overrides: user_dll_overrides,
        graphics_override,
        dxmt_conf_overrides: legacy.dxmt_conf_overrides,
        turnip,
        fex_tso,
        ..GameSettings::default()
    };

    Ok(MigratedProfile { facts, settings })
}

fn normalize_legacy_mode(mode: &str) -> String {
    match mode {
        "native,builtin" => "n,b".to_string(),
        "builtin,native" => "b,n".to_string(),
        other => other.to_string(),
    }
}

fn is_default_disabled(name: &str, mode: &str) -> bool {
    matches!(name, "mscoree" | "mshtml" | "winemenubuilder.exe")
        && matches!(mode, "d" | "disabled")
}

fn is_backend_dll(graphics: GraphicsPath, name: &str, mode: &str) -> bool {
    if graphics == GraphicsPath::DxmtMetal && mode == "b" {
        return matches!(name, "dxmt_native" | "winemetal");
    }
    if graphics == GraphicsPath::DxmtMetal && mode == "n" {
        return matches!(name, "dxgi" | "d3d11" | "dxmt_native" | "winemetal");
    }
    if mode != "n,b" {
        return false;
    }
    match graphics {
        GraphicsPath::CncDdraw => name == "ddraw",
        GraphicsPath::DxvkVulkan => matches!(name, "d3d9" | "d3d11" | "dxgi" | "d3d10core"),
        GraphicsPath::DxmtMetal => matches!(
            name,
            "d3d8"
                | "d3d9"
                | "d3d10"
                | "d3d10_1"
                | "d3d10core"
                | "d3d11"
                | "dxgi"
                | "winemetal"
                | "dxmt_native"
        ),
        GraphicsPath::GdiDirtySurface | GraphicsPath::OpenGlVulkan => false,
    }
}
