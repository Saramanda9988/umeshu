//! 面向管理器界面渲染的 `GameSettings` 字段模式描述。

use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use umeshu_profile::PROFILE_SCHEMA_VERSION;

/// 设置项所属的界面分组。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum SettingGroup {
    /// 运行与主程序设置。
    Runtime,
    /// 画面、分辨率与帧率设置。
    Graphics,
    /// 字体替换与字形平滑设置。
    Fonts,
    /// 触控与快捷操作输入设置。
    Input,
    /// 驱动、翻译器与调试等高级设置。
    Advanced,
}

/// 设置项控件对应的字段数据类型。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum SettingFieldType {
    /// 单行字符串（可空）。
    String,
    /// 字符串列表。
    StringList,
    /// 字符串键值对映射。
    StringMap,
    /// 有限枚举单选项。
    Enum,
    /// 整数（可空或带预设选项）。
    Integer,
    /// 像素分辨率 `{ width, height }`（可空）。
    Resolution,
    /// 三态开关（`auto` / `on` / `off`）。
    TriState,
}

/// 枚举或预设整数设置项的单个可选值。
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct SettingOption {
    /// 序列化到 `GameSettings` 中的实际值。
    pub value: String,
    /// 展示给用户的简短标签。
    pub label: String,
}

/// 单个 `GameSettings` 字段的完整元数据描述。
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct SettingFieldSchema {
    /// 对应 `GameSettings` JSON 的字段名。
    pub key: String,
    /// 所属界面分组。
    pub group: SettingGroup,
    /// 界面展示名称。
    pub label: String,
    /// 控件数据类型。
    pub field_type: SettingFieldType,
    /// 枚举或推荐预设选项列表。
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub options: Vec<SettingOption>,
    /// 该字段在 [`umeshu_profile::GameSettings::default`] 下的默认 JSON 值。
    pub default_value: Value,
    /// 修改该字段后是否需要重启游戏进程才会生效。
    pub requires_restart: bool,
    /// 面向用户或开发者的字段说明。
    pub description: String,
}

/// 完整的 `GameSettings` 元数据模式清单。
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct SettingsSchema {
    /// 对应的 `GameSettings` 模式版本号。
    pub schema_version: u32,
    /// 所有可配置字段的有序描述列表。
    pub fields: Vec<SettingFieldSchema>,
}

fn opt(value: &str, label: &str) -> SettingOption {
    SettingOption {
        value: value.to_string(),
        label: label.to_string(),
    }
}

fn tri_state_options() -> Vec<SettingOption> {
    vec![opt("auto", "Auto"), opt("on", "On"), opt("off", "Off")]
}

/// 返回完整描述 [`umeshu_profile::GameSettings`] 全部可调字段的 [`SettingsSchema`]。
#[must_use]
pub fn settings_schema() -> SettingsSchema {
    SettingsSchema {
        schema_version: PROFILE_SCHEMA_VERSION,
        fields: vec![
            SettingFieldSchema {
                key: "executable".to_string(),
                group: SettingGroup::Runtime,
                label: "Executable".to_string(),
                field_type: SettingFieldType::String,
                options: vec![],
                default_value: Value::Null,
                requires_restart: true,
                description: "Game-relative executable path overriding the detected primary executable.".to_string(),
            },
            SettingFieldSchema {
                key: "windows_version".into(),
                group: SettingGroup::Runtime,
                label: "Windows Version".into(),
                field_type: SettingFieldType::Enum,
                options: crate::locale::WINDOWS_VERSIONS.iter().map(|v| opt(v, v)).collect(),
                default_value: Value::Null,
                requires_restart: true,
                description: "Windows version reported by Wine. Auto uses the prefix default.".into(),
            },
            SettingFieldSchema {
                key: "working_dir".to_string(),
                group: SettingGroup::Runtime,
                label: "Working Directory".to_string(),
                field_type: SettingFieldType::String,
                options: vec![],
                default_value: Value::Null,
                requires_restart: true,
                description: "Game-relative working directory (defaults to '.').".to_string(),
            },
            SettingFieldSchema {
                key: "text_locale".to_string(),
                group: SettingGroup::Runtime,
                label: "Text Locale".to_string(),
                field_type: SettingFieldType::Enum,
                options: vec![
                    opt("ja_jp_sjis", "Japanese (Shift-JIS / CP932)"),
                    opt("zh_cn_gbk", "Simplified Chinese (GBK / CP936)"),
                    opt("zh_tw_big5", "Traditional Chinese (Big5 / CP950)"),
                    opt("utf8", "UTF-8 (CP65001)"),
                ],
                default_value: Value::Null,
                requires_restart: true,
                description: "Locale and ANSI codepage passed to Wine; null uses auto-detected locale.".to_string(),
            },
            SettingFieldSchema {
                key: "extra_args".to_string(),
                group: SettingGroup::Runtime,
                label: "Extra Arguments".to_string(),
                field_type: SettingFieldType::StringList,
                options: vec![],
                default_value: json!([]),
                requires_restart: true,
                description: "Additional command-line arguments appended when launching the executable.".to_string(),
            },
            SettingFieldSchema {
                key: "dll_overrides".to_string(),
                group: SettingGroup::Runtime,
                label: "DLL Overrides".to_string(),
                field_type: SettingFieldType::StringMap,
                options: vec![],
                default_value: json!({}),
                requires_restart: true,
                description: "Per-DLL WINEDLLOVERRIDES entries merged after proxy and graphics backend DLLs.".to_string(),
            },
            SettingFieldSchema {
                key: "prefix_id".to_string(),
                group: SettingGroup::Runtime,
                label: "Wine Prefix ID".to_string(),
                field_type: SettingFieldType::String,
                options: vec![],
                default_value: Value::Null,
                requires_restart: true,
                description: "Optional custom Wine prefix identifier; null selects the default managed prefix.".to_string(),
            },
            SettingFieldSchema {
                key: "disc_images".to_string(),
                group: SettingGroup::Runtime,
                label: "Disc Images".to_string(),
                field_type: SettingFieldType::StringList,
                options: vec![],
                default_value: json!([]),
                requires_restart: true,
                description: "List of disc image paths associated with this title.".to_string(),
            },
            SettingFieldSchema {
                key: "audio_driver".to_string(),
                group: SettingGroup::Runtime,
                label: "Audio Driver".to_string(),
                field_type: SettingFieldType::Enum,
                options: vec![
                    opt("auto", "Auto"),
                    opt("aaudio", "AAudio"),
                    opt("disabled", "Disabled"),
                ],
                default_value: json!("auto"),
                requires_restart: true,
                description: "Wine audio driver backend selection.".to_string(),
            },
            SettingFieldSchema {
                key: "virtual_desktop".to_string(),
                group: SettingGroup::Graphics,
                label: "Virtual Desktop Resolution".to_string(),
                field_type: SettingFieldType::Resolution,
                options: vec![],
                default_value: Value::Null,
                requires_restart: true,
                description: "Explicit virtual desktop width and height; null derives from host display (>= 1920x1080).".to_string(),
            },
            SettingFieldSchema {
                key: "game_resolution".to_string(),
                group: SettingGroup::Graphics,
                label: "Game Resolution".to_string(),
                field_type: SettingFieldType::Resolution,
                options: vec![],
                default_value: Value::Null,
                requires_restart: true,
                description: "Requested render resolution forwarded to Unity flags or cnc-ddraw ddraw.ini.".to_string(),
            },
            SettingFieldSchema {
                key: "window_mode".to_string(),
                group: SettingGroup::Graphics,
                label: "Window Mode".to_string(),
                field_type: SettingFieldType::Enum,
                options: vec![
                    opt("auto", "Auto"),
                    opt("fullscreen", "Fullscreen"),
                    opt("windowed", "Windowed"),
                ],
                default_value: json!("auto"),
                requires_restart: true,
                description: "Windowed or fullscreen preference for Unity and cnc-ddraw.".to_string(),
            },
            SettingFieldSchema {
                key: "scaling".to_string(),
                group: SettingGroup::Graphics,
                label: "Scaling Mode".to_string(),
                field_type: SettingFieldType::Enum,
                options: vec![
                    opt("fit", "Fit (Aspect Ratio)"),
                    opt("integer", "Integer Scale"),
                    opt("stretch", "Stretch"),
                    opt("fill", "Fill (Center Crop)"),
                ],
                default_value: json!("fit"),
                requires_restart: false,
                description: "Fill preserves the aspect ratio and crops the centered image to cover the viewport.".to_string(),
            },
            SettingFieldSchema {
                key: "upscaler".to_string(),
                group: SettingGroup::Graphics,
                label: "Upscaler".to_string(),
                field_type: SettingFieldType::Enum,
                options: vec![
                    opt("off", "Off"),
                    opt("fsr1", "FSR 1.0 (2x)"),
                    opt("anime4k_fast", "Anime4K Fast (2x)"),
                ],
                default_value: json!("off"),
                requires_restart: false,
                description: "Post-processing upscaler filter.".to_string(),
            },
            SettingFieldSchema {
                key: "frame_rate_cap".to_string(),
                group: SettingGroup::Graphics,
                label: "Frame Rate Cap".to_string(),
                field_type: SettingFieldType::Integer,
                options: vec![
                    opt("30", "30 FPS"),
                    opt("45", "45 FPS"),
                    opt("60", "60 FPS (Default)"),
                    opt("0", "Unlimited"),
                ],
                default_value: Value::Null,
                requires_restart: false,
                description: "Target FPS cap: null defaults to 60, 0 disables limiting, positive values clamp to 15..=120.".to_string(),
            },
            SettingFieldSchema {
                key: "graphics_override".to_string(),
                group: SettingGroup::Graphics,
                label: "Graphics Backend".to_string(),
                field_type: SettingFieldType::Enum,
                options: vec![
                    opt("auto", "Auto"),
                    opt("gdi", "GDI Direct Surface"),
                    opt("cnc_ddraw", "cnc-ddraw"),
                    opt("dxvk", "DXVK (Vulkan)"),
                    opt("dxmt", "DXMT (Metal, macOS)"),
                    opt("opengl", "OpenGL (Zink / Vulkan)"),
                ],
                default_value: json!("auto"),
                requires_restart: true,
                description: "Override the recommended graphics translation backend.".to_string(),
            },
            SettingFieldSchema {
                key: "orientation".to_string(),
                group: SettingGroup::Graphics,
                label: "Screen Orientation".to_string(),
                field_type: SettingFieldType::Enum,
                options: vec![
                    opt("auto", "Auto"),
                    opt("landscape", "Landscape"),
                    opt("portrait", "Portrait"),
                ],
                default_value: json!("auto"),
                requires_restart: false,
                description: "Preferred display orientation while running.".to_string(),
            },
            SettingFieldSchema {
                key: "font_map".to_string(),
                group: SettingGroup::Fonts,
                label: "Font Substitution Map".to_string(),
                field_type: SettingFieldType::StringMap,
                options: vec![],
                default_value: json!({}),
                requires_restart: true,
                description: "Map Windows font family names (e.g. 'MS Gothic') to target font family names or 'auto'.".to_string(),
            },
            SettingFieldSchema {
                key: "font_smoothing".to_string(),
                group: SettingGroup::Fonts,
                label: "Font Smoothing".to_string(),
                field_type: SettingFieldType::Enum,
                options: vec![
                    opt("game", "Game Default"),
                    opt("on", "Force On"),
                    opt("off", "Force Off"),
                ],
                default_value: json!("game"),
                requires_restart: true,
                description: "Controls Wine HKCU FontSmoothing / FontSmoothingType registry values.".to_string(),
            },
            SettingFieldSchema {
                key: "touch_mode".to_string(),
                group: SettingGroup::Input,
                label: "Touch Mode".to_string(),
                field_type: SettingFieldType::Enum,
                options: vec![
                    opt("direct", "Direct Touch"),
                    opt("trackpad", "Relative Trackpad"),
                ],
                default_value: json!("direct"),
                requires_restart: false,
                description: "Touchscreen pointer mapping mode.".to_string(),
            },
            SettingFieldSchema {
                key: "fast_forward_mode".to_string(),
                group: SettingGroup::Input,
                label: "Fast-Forward Trigger".to_string(),
                field_type: SettingFieldType::Enum,
                options: vec![opt("hold", "Hold"), opt("toggle", "Toggle")],
                default_value: json!("hold"),
                requires_restart: false,
                description: "Behavior of the visual novel fast-forward shortcut.".to_string(),
            },
            SettingFieldSchema {
                key: "turnip".to_string(),
                group: SettingGroup::Advanced,
                label: "Mesa Turnip Driver".to_string(),
                field_type: SettingFieldType::TriState,
                options: tri_state_options(),
                default_value: json!("auto"),
                requires_restart: true,
                description: "Whether to load the bundled Mesa Turnip Vulkan driver on Android.".to_string(),
            },
            SettingFieldSchema {
                key: "turnip_debug".to_string(),
                group: SettingGroup::Advanced,
                label: "Turnip Debug Flags (TU_DEBUG)".to_string(),
                field_type: SettingFieldType::String,
                options: vec![],
                default_value: Value::Null,
                requires_restart: true,
                description: "Override TU_DEBUG environment variable (empty by default on DXVK for automatic GMEM/UBWC; 'sysmem,noubwc' on OpenGL/Zink).".to_string(),
            },
            SettingFieldSchema {
                key: "fex_tso".to_string(),
                group: SettingGroup::Advanced,
                label: "FEX Memory Ordering (TSO)".to_string(),
                field_type: SettingFieldType::TriState,
                options: tri_state_options(),
                default_value: json!("auto"),
                requires_restart: true,
                description: "Controls FEX_TSOENABLED on ARM64 Android and macOS. Auto enables TSO to avoid weak-memory lock stalls.".to_string(),
            },
            SettingFieldSchema {
                key: "fex_x87_reduced_precision".to_string(),
                group: SettingGroup::Advanced,
                label: "FEX x87 Reduced Precision".to_string(),
                field_type: SettingFieldType::TriState,
                options: tri_state_options(),
                default_value: json!("auto"),
                requires_restart: true,
                description: "Controls FEX_X87REDUCEDPRECISION on ARM64 Android and macOS. Auto enables it for x86 executables.".to_string(),
            },
            SettingFieldSchema {
                key: "dxvk_conf_overrides".to_string(),
                group: SettingGroup::Advanced,
                label: "DXVK Config Overrides".to_string(),
                field_type: SettingFieldType::StringMap,
                options: vec![],
                default_value: json!({}),
                requires_restart: true,
                description: "Additional key-value pairs written into prefix dxvk.conf.".to_string(),
            },
            SettingFieldSchema {
                key: "dxmt_conf_overrides".to_string(),
                group: SettingGroup::Advanced,
                label: "DXMT Config Overrides".to_string(),
                field_type: SettingFieldType::StringMap,
                options: vec![],
                default_value: json!({}),
                requires_restart: true,
                description: "Additional key-value pairs written into prefix dxmt.conf.".to_string(),
            },
            SettingFieldSchema {
                key: "wine_debug".to_string(),
                group: SettingGroup::Advanced,
                label: "WINEDEBUG".to_string(),
                field_type: SettingFieldType::String,
                options: vec![],
                default_value: Value::Null,
                requires_restart: true,
                description: "Override WINEDEBUG channel filter (defaults to '-all,err+all').".to_string(),
            },
            SettingFieldSchema {
                key: "env_overrides".to_string(),
                group: SettingGroup::Advanced,
                label: "Environment Overrides".to_string(),
                field_type: SettingFieldType::StringMap,
                options: vec![],
                default_value: json!({}),
                requires_restart: true,
                description: "Custom environment variables applied last over generated launch environment.".to_string(),
            },
        ],
    }
}
