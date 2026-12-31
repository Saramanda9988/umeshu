//! `cnc-ddraw` 图形通路规划与 `ddraw.ini` 纯内存合成。

use super::{GraphicsPlanOutput, effective_fps_cap};
use crate::{DeviceCaps, LiveControlsPlan, StageFile, StageMode, SurfaceBackendKind, WriteFile};
use std::collections::BTreeMap;
use umeshu_profile::{ExecutableArch, GameFacts, GameSettings, WindowMode};

/// 生成 `cnc-ddraw` 通路的暂存、配置与 DLL 覆盖计划。
///
/// 所有生成的 `ddraw.ini` 仅写入 prefix 内（`umeshu-overrides/ddraw.ini` 与
/// `drive_c/windows/syswow64/ddraw.ini`），绝不回写或修改游戏目录。
/// 即使入口程序是 x64（如 64 位汉化启动器），也会将 32 位 `cnc-ddraw` 与配置部署到
/// `syswow64`，确保后续拉起的 32 位 DirectDraw 游戏进程正常生效。
pub(crate) fn plan_cnc_ddraw(
    _arch: ExecutableArch,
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
        stage_files.push(StageFile {
            asset_id: "cnc-ddraw/ddraw.dll".to_string(),
            target_in_prefix: "drive_c/windows/syswow64/ddraw.dll".to_string(),
            mode: StageMode::Copy,
            optional: false,
        });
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
    write_files.push(WriteFile {
        target_in_prefix: "drive_c/windows/syswow64/ddraw.ini".to_string(),
        contents: ini_content,
        overwrite: true,
    });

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
    if find_ini_key(&content, "singlecpu").is_none() {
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

// A file without section headers can be a legacy INI fragment.
fn ddraw_section(content: &str) -> Option<std::ops::Range<usize>> {
    let mut offset = 0;
    let mut start = Some(0);
    for line in content.split_inclusive('\n') {
        let trimmed = line.trim_start();
        if let Some((name, _)) = trimmed.strip_prefix('[').and_then(|s| s.split_once(']')) {
            if let Some(begin) = start
                && begin != 0
            {
                return Some(begin..offset);
            }
            start = name
                .trim()
                .eq_ignore_ascii_case("ddraw")
                .then_some(offset + line.len());
        }
        offset += line.len();
    }
    start.map(|begin| begin..content.len())
}

pub(crate) fn is_ini_fragment_with_key(content: &str, key: &str) -> bool {
    ddraw_section(content).is_some_and(|s| s.start == 0) && find_ini_key(content, key).is_some()
}

pub(super) fn uses_opengl(content: &str) -> bool {
    find_ini_key(content, "renderer").is_some_and(|range| {
        let renderer = content[range].split([';', '#']).next().unwrap_or_default().trim();
        renderer.eq_ignore_ascii_case("opengl") || renderer.eq_ignore_ascii_case("openglcore")
    })
}

fn find_ini_key(content: &str, key: &str) -> Option<std::ops::Range<usize>> {
    let section = ddraw_section(content)?;
    let mut offset = section.start;
    for line in content[section].split_inclusive('\n') {
        if let Some((name, _)) = line.split_once('=')
            && name.trim().eq_ignore_ascii_case(key)
        {
            let end = line.trim_end_matches(['\r', '\n']).len();
            return Some(offset + name.len() + 1..offset + end);
        }
        offset += line.len();
    }
    None
}

/// 更新 `[ddraw]` 节的首个匹配值，保留其他节和原有换行符。
pub(crate) fn patch_ini_key(content: &str, key: &str, value: &str) -> String {
    let mut out = content.to_owned();
    if let Some(range) = find_ini_key(content, key) {
        out.replace_range(range, value);
        return out;
    }

    let newline = if content.contains("\r\n") {
        "\r\n"
    } else {
        "\n"
    };
    let entry = format!("{key}={value}{newline}");
    if let Some(section) = ddraw_section(content).filter(|s| s.start > 0) {
        if content[..section.start].ends_with('\n') {
            out.insert_str(section.start, &entry);
        } else {
            out.push_str(newline);
            out.push_str(&entry);
        }
    } else {
        if !out.is_empty() && !out.ends_with('\n') {
            out.push_str(newline);
        }
        out.push_str("[ddraw]");
        out.push_str(newline);
        out.push_str(&entry);
    }
    out
}
