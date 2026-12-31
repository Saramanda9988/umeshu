//! `LaunchPlan` 安全与合法性校验。
//!
//! 除 [`crate::plan`] 内部自动校验外，执行器在 `beforeLaunch` 等钩子修改
//! [`LaunchPlan`] 后也应再次调用 [`validate_plan`]。

use crate::{LAUNCH_SCHEMA_VERSION, LaunchError, LaunchPlan, RegistryValue};

/// 校验 [`LaunchPlan`] 是否满足路径边界、显示尺寸、环境变量与 `WINEDLLOVERRIDES` 语法约束。
pub fn validate_plan(plan: &LaunchPlan) -> Result<(), LaunchError> {
    if plan.schema_version != LAUNCH_SCHEMA_VERSION {
        return Err(LaunchError::UnsupportedSchemaVersion {
            component: "launch_plan",
            version: plan.schema_version,
        });
    }

    if (plan.graphics == umeshu_profile::GraphicsPath::DxmtMetal)
        != (plan.surface_backend == crate::SurfaceBackendKind::Metal)
        || (plan.surface_backend == crate::SurfaceBackendKind::Metal && plan.use_turnip)
    {
        return Err(LaunchError::InvalidArgument(
            "DXMT requires a Metal surface without Turnip".into(),
        ));
    }
    validate_prefix_id(&plan.prefix_id)?;
    // Both PE applications and batch scripts use the same game-relative boundary.
    validate_relative_path("executable", &plan.executable, false)?;
    if let Some(disc) = &plan.disc_image {
        if !disc.to_ascii_lowercase().ends_with(".iso") || disc.contains('\0') {
            return Err(LaunchError::InvalidArgument(
                "disc_image must name an ISO file".into(),
            ));
        }
        if !std::path::Path::new(disc).is_absolute() {
            validate_relative_path("disc_image", disc, false)?;
        }
    }
    for entry in &plan.registry {
        if crate::locale::is_windows_version(entry) {
            match &entry.value {
                RegistryValue::Delete => {}
                RegistryValue::String(version)
                    if version != "auto"
                        && crate::locale::WINDOWS_VERSIONS.contains(&version.as_str()) => {}
                _ => {
                    return Err(LaunchError::InvalidArgument(
                        "unsupported Wine Windows version".into(),
                    ));
                }
            }
        }
    }
    validate_relative_path("working_dir", &plan.working_dir, true)?;

    if plan.display.virtual_width == 0 || plan.display.virtual_height == 0 {
        return Err(LaunchError::InvalidDisplaySize {
            width: plan.display.virtual_width,
            height: plan.display.virtual_height,
        });
    }

    for (idx, stage) in plan.stage_files.iter().enumerate() {
        validate_relative_path(
            &format!("stage_files[{idx}].target_in_prefix"),
            &stage.target_in_prefix,
            false,
        )?;
        if stage.asset_id.is_empty() || stage.asset_id.contains('\0') {
            return Err(LaunchError::InvalidPath {
                field: format!("stage_files[{idx}].asset_id"),
                value: stage.asset_id.clone(),
                reason: "asset_id must be non-empty and must not contain NUL bytes",
            });
        }
    }

    for (idx, write) in plan.write_files.iter().enumerate() {
        validate_relative_path(
            &format!("write_files[{idx}].target_in_prefix"),
            &write.target_in_prefix,
            false,
        )?;
    }

    if let Some(ref fps_file) = plan.live_controls.target_fps_file {
        validate_relative_path("live_controls.target_fps_file", fps_file, false)?;
    }

    for (key, rel_path) in &plan.prefix_env_paths {
        validate_env_key(key)?;
        validate_relative_path(&format!("prefix_env_paths.{key}"), rel_path, false)?;
    }

    for (key, value) in &plan.env {
        validate_env_key(key)?;
        if value.contains('\0') {
            return Err(LaunchError::InvalidEnvEntry {
                key: key.clone(),
                reason: "environment value must not contain NUL bytes",
            });
        }
    }

    if let Some(overrides) = plan.env.get("WINEDLLOVERRIDES")
        && !overrides.is_empty()
    {
        validate_winedlloverrides(overrides)?;
    }

    for arg in &plan.args {
        if arg.contains('\0') {
            return Err(LaunchError::InvalidArgument(
                "argument must not contain NUL bytes".to_string(),
            ));
        }
    }

    for cmd in &plan.pre_commands {
        if cmd.is_empty() {
            return Err(LaunchError::InvalidArgument(
                "pre_command must not be empty".to_string(),
            ));
        }
        for arg in cmd {
            if arg.contains('\0') {
                return Err(LaunchError::InvalidArgument(
                    "pre_command argument must not contain NUL bytes".to_string(),
                ));
            }
        }
    }

    Ok(())
}

/// 校验 prefix 标识符（禁止空值、`.`、`..`、路径分隔符与 NUL）。
pub(crate) fn validate_prefix_id(prefix_id: &str) -> Result<(), LaunchError> {
    if prefix_id.is_empty()
        || prefix_id == "."
        || prefix_id == ".."
        || prefix_id.contains('/')
        || prefix_id.contains('\\')
        || prefix_id.contains('\0')
    {
        return Err(LaunchError::InvalidPrefixId(prefix_id.to_string()));
    }
    Ok(())
}

/// 校验相对路径：禁止绝对路径、Windows 盘符、反斜杠、`..` 越界与 NUL 字节。
pub(crate) fn validate_relative_path(
    field: &str,
    value: &str,
    allow_dot: bool,
) -> Result<(), LaunchError> {
    if value.is_empty() {
        return Err(LaunchError::InvalidPath {
            field: field.to_string(),
            value: value.to_string(),
            reason: "path must not be empty",
        });
    }
    if value.contains('\0') {
        return Err(LaunchError::InvalidPath {
            field: field.to_string(),
            value: value.to_string(),
            reason: "path must not contain NUL bytes",
        });
    }
    if value.starts_with('/') || value.starts_with('\\') {
        return Err(LaunchError::InvalidPath {
            field: field.to_string(),
            value: value.to_string(),
            reason: "absolute paths are not allowed",
        });
    }
    if value.contains('\\') {
        return Err(LaunchError::InvalidPath {
            field: field.to_string(),
            value: value.to_string(),
            reason: "backslashes are not allowed; use '/' separators",
        });
    }
    let bytes = value.as_bytes();
    if bytes.len() >= 2 && bytes[0].is_ascii_alphabetic() && bytes[1] == b':' {
        return Err(LaunchError::InvalidPath {
            field: field.to_string(),
            value: value.to_string(),
            reason: "Windows drive-qualified paths are not allowed",
        });
    }
    if value == "." && !allow_dot {
        return Err(LaunchError::InvalidPath {
            field: field.to_string(),
            value: value.to_string(),
            reason: "'.' is not allowed for this path field",
        });
    }
    for segment in value.split('/') {
        if segment == ".." {
            return Err(LaunchError::InvalidPath {
                field: field.to_string(),
                value: value.to_string(),
                reason: "parent directory traversal ('..') is not allowed",
            });
        }
        if segment.is_empty() {
            return Err(LaunchError::InvalidPath {
                field: field.to_string(),
                value: value.to_string(),
                reason: "empty path segment (leading/trailing/double '/') is not allowed",
            });
        }
    }
    Ok(())
}

pub(crate) fn validate_dxmt_conf(
    entries: &std::collections::BTreeMap<String, String>,
) -> Result<(), LaunchError> {
    for (key, value) in entries {
        if key.is_empty()
            || !key
                .bytes()
                .all(|c| c.is_ascii_alphanumeric() || b"._-".contains(&c))
            || value.contains(['\0', '\r', '\n'])
        {
            return Err(LaunchError::InvalidArgument(
                "dxmt_conf_overrides requires a valid option name and a single-line value".into(),
            ));
        }
    }
    Ok(())
}

fn validate_env_key(key: &str) -> Result<(), LaunchError> {
    if key.is_empty() {
        return Err(LaunchError::InvalidEnvEntry {
            key: key.to_string(),
            reason: "environment key must not be empty",
        });
    }
    if key.contains('\0') || key.contains('=') {
        return Err(LaunchError::InvalidEnvEntry {
            key: key.to_string(),
            reason: "environment key must not contain NUL or '='",
        });
    }
    Ok(())
}

/// 校验 `WINEDLLOVERRIDES` 语法（`name[,name2]=mode[;...]`）。
pub(crate) fn validate_winedlloverrides(spec: &str) -> Result<(), LaunchError> {
    for entry in spec.split(';') {
        if entry.is_empty() {
            return Err(LaunchError::InvalidDllOverrides(
                "empty entry in WINEDLLOVERRIDES".to_string(),
            ));
        }
        let Some((names_part, mode_part)) = entry.split_once('=') else {
            return Err(LaunchError::InvalidDllOverrides(format!(
                "missing '=' in WINEDLLOVERRIDES entry '{entry}'"
            )));
        };
        if names_part.is_empty() {
            return Err(LaunchError::InvalidDllOverrides(format!(
                "empty DLL name in WINEDLLOVERRIDES entry '{entry}'"
            )));
        }
        for name in names_part.split(',') {
            if name.is_empty()
                || name
                    .chars()
                    .any(|c| c.is_whitespace() || c.is_control() || c == ';')
            {
                return Err(LaunchError::InvalidDllOverrides(format!(
                    "invalid DLL name '{name}' in WINEDLLOVERRIDES"
                )));
            }
        }
        if mode_part.is_empty() {
            return Err(LaunchError::InvalidDllOverrides(format!(
                "empty override mode in WINEDLLOVERRIDES entry '{entry}'"
            )));
        }
        for token in mode_part.split(',') {
            if !matches!(
                token,
                "n" | "b" | "d" | "native" | "builtin" | "disabled"
            ) {
                return Err(LaunchError::InvalidDllOverrides(format!(
                    "invalid override mode token '{token}' in WINEDLLOVERRIDES entry '{entry}'"
                )));
            }
        }
    }
    Ok(())
}
