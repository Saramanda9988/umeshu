//! `cnc-ddraw` 图形通路规划与 `ddraw.ini` 纯内存合成。

use super::{GraphicsPlanOutput, effective_fps_cap};
use crate::{DeviceCaps, LiveControlsPlan, StageFile, StageMode, SurfaceBackendKind, WriteFile};
use std::collections::BTreeMap;
use umeshu_profile::{ExecutableArch, GameFacts, GameSettings, WindowMode};

/// 生成 `cnc-ddraw` 通路的暂存、配置与 DLL 覆盖计划。
///
/// 所有生成的 `ddraw.ini` 仅写入 prefix 内（`umeshu-overrides/ddraw.ini` 与 x86 时的
/// `drive_c/windows/syswow64/ddraw.ini`），绝不回写或修改游戏目录。
pub(crate) fn plan_cnc_ddraw(
    arch: ExecutableArch,
    facts: &GameFacts,
    settings: &GameSettings,
    caps: &DeviceCaps,
) -> GraphicsPlanOutput {
    let mut stage_files = Vec::new();
    let mut write_files = Vec::new();
    let mut backend_dll_overrides = Vec::new();
    let mut warnings = Vec::new();

    if caps.available_components.cnc_ddraw {
        stage_files.push(StageFile {
            asset_id: "cnc-ddraw/ddraw.dll".to_string(),
            target_in_prefix: "umeshu-overrides/ddraw.dll".to_string(),
            mode: StageMode::Copy,
            optional: false,
        });
        if arch == ExecutableArch::X86 {
            stage_files.push(StageFile {
                asset_id: "cnc-ddraw/ddraw.dll".to_string(),
                target_in_prefix: "drive_c/windows/syswow64/ddraw.dll".to_string(),
                mode: StageMode::Copy,
                optional: false,
            });
        }
        backend_dll_overrides.push(("ddraw".to_string(), "n,b".to_string()));
    } else {
        warnings.push(
            "cnc-ddraw component is not staged; falling back to Wine builtin ddraw".to_string(),
        );
    }

    let ini_content = build_ddraw_ini(facts, settings);
    write_files.push(WriteFile {
        target_in_prefix: "umeshu-overrides/ddraw.ini".to_string(),
        contents: ini_content.clone(),
        overwrite: true,
    });
    if arch == ExecutableArch::X86 {
        write_files.push(WriteFile {
            target_in_prefix: "drive_c/windows/syswow64/ddraw.ini".to_string(),
            contents: ini_content,
            overwrite: true,
        });
    }

    GraphicsPlanOutput {
        surface_backend: SurfaceBackendKind::Cpu,
        use_turnip: false,
        backend_dll_overrides,
        env: BTreeMap::new(),
        prefix_env_paths: BTreeMap::new(),
        stage_files,
        write_files,
        live_controls: LiveControlsPlan::default(),
        warnings,
    }
}

/// 以游戏附带的 `ddraw.ini`（如有）或默认模板为基底，应用帧率、窗口模式与分辨率设置。
#[must_use]
pub fn build_ddraw_ini(facts: &GameFacts, settings: &GameSettings) -> String {
    let fps = effective_fps_cap(settings.frame_rate_cap);
    let default_ini = format!(
        "[ddraw]\nrenderer=gdi\nwindowed=true\nfullscreen=false\nborder=false\nmaintas=true\nvsync=false\nmaxfps={fps}\nsinglecpu=false\n"
    );
    let mut content = facts
        .bundled_configs
        .ddraw_ini_content
        .clone()
        .unwrap_or(default_ini);

    // big.LITTLE 架构上必须避免 cnc-ddraw 默认 singlecpu=true 将进程绑死在小核 CPU 0。
    if !has_ini_key(&content, "singlecpu") {
        content = patch_ini_key(&content, "singlecpu", "false");
    }
    content = patch_ini_key(&content, "maxfps", &fps.to_string());

    match settings.window_mode {
        WindowMode::Auto => {}
        WindowMode::Windowed => {
            content = patch_ini_key(&content, "windowed", "true");
            content = patch_ini_key(&content, "fullscreen", "false");
        }
        WindowMode::Fullscreen => {
            content = patch_ini_key(&content, "windowed", "false");
            content = patch_ini_key(&content, "fullscreen", "true");
        }
    }

    if let Some(res) = settings.game_resolution
        && res.width > 0
        && res.height > 0
    {
        content = patch_ini_key(&content, "width", &res.width.to_string());
        content = patch_ini_key(&content, "height", &res.height.to_string());
    }

    content
}

fn has_ini_key(content: &str, key: &str) -> bool {
    content.lines().any(|line| match_ini_key_prefix(line, key).is_some())
}

fn match_ini_key_prefix<'a>(line: &'a str, key: &str) -> Option<&'a str> {
    let line_no_cr = line.strip_suffix('\r').unwrap_or(line);
    let trimmed_start = line_no_cr.trim_start();
    let leading_len = line_no_cr.len() - trimmed_start.len();
    if trimmed_start.len() < key.len() {
        return None;
    }
    if !trimmed_start.is_char_boundary(key.len()) {
        return None;
    }
    let (candidate, rest) = trimmed_start.split_at(key.len());
    if !candidate.eq_ignore_ascii_case(key) {
        return None;
    }
    let rest_after_ws = rest.trim_start();
    if !rest_after_ws.starts_with('=') {
        return None;
    }
    let ws_before_eq = rest.len() - rest_after_ws.len();
    let eq_end = leading_len + key.len() + ws_before_eq + 1;
    Some(&line_no_cr[..eq_end])
}

fn is_ddraw_section(line: &str) -> bool {
    line.trim().eq_ignore_ascii_case("[ddraw]")
}

/// 替换首个匹配的 INI 键；若不存在则插入到 `[ddraw]` 节下方，或追加新的 `[ddraw]` 节。
pub(crate) fn patch_ini_key(content: &str, key: &str, value: &str) -> String {
    let trailing_newline = content.ends_with('\n');
    let mut lines: Vec<String> = content
        .lines()
        .map(|l| l.strip_suffix('\r').unwrap_or(l).to_string())
        .collect();

    for line in &mut lines {
        if let Some(prefix) = match_ini_key_prefix(line, key) {
            *line = format!("{prefix}{value}");
            let mut out = lines.join("\n");
            if trailing_newline || !out.is_empty() {
                out.push('\n');
            }
            return out;
        }
    }

    if let Some(idx) = lines.iter().position(|l| is_ddraw_section(l)) {
        lines.insert(idx + 1, format!("{key}={value}"));
        let mut out = lines.join("\n");
        out.push('\n');
        return out;
    }

    let mut out = content.to_string();
    if !out.is_empty() && !out.ends_with('\n') {
        out.push('\n');
    }
    out.push_str(&format!("[ddraw]\n{key}={value}\n"));
    out
}
