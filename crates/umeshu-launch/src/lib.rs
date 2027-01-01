//! 跨平台 Wine 启动方案规划器、校验器与设置模式清单。
//!
//! 给定只读游戏事实（[`GameFacts`]）、用户设置（[`GameSettings`]）与宿主设备能力
//! （[`DeviceCaps`]），生成确定性的 [`LaunchPlan`]，供 Android 和 macOS
//! 执行器配置文件、注册表和进程参数。

pub mod fonts;
pub mod graphics;
pub mod locale;
pub mod overrides;
pub mod schema;
pub mod validate;

use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::fmt;
use umeshu_profile::{
    EngineKind, ExecutableArch, FastForwardMode, GameFacts, GameSettings, GraphicsPath,
    Orientation, PROFILE_SCHEMA_VERSION, ScalingMode, TouchMode, TriState, UpscalerMode, WindowMode,
};

pub use overrides::{LaunchOverrides, apply_overrides};
pub use schema::{
    SettingFieldSchema, SettingFieldType, SettingGroup, SettingOption, SettingsSchema,
    settings_schema,
};
pub use validate::validate_plan;

/// `DeviceCaps` 与 `LaunchPlan` 的模式版本号。
pub const LAUNCH_SCHEMA_VERSION: u32 = 1;

const fn default_launch_schema_version() -> u32 {
    LAUNCH_SCHEMA_VERSION
}

/// 宿主操作系统平台。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Platform {
    /// Android 平台（Bionic Wine + FEX + Turnip/系统 Vulkan）。
    Android,
    /// macOS Apple Silicon，使用随包提供的 ARM64 Wine、FEX 和 MoltenVK。
    Macos,
}

/// 宿主 CPU 指令集架构。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum HostArch {
    /// ARM64 / AArch64。
    Aarch64,
    /// x86-64。
    #[serde(rename = "x86_64")]
    X86_64,
}

/// 宿主显示屏幕能力摘要。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Serialize, Deserialize)]
#[serde(default)]
pub struct DisplayCaps {
    /// 屏幕物理宽度（像素）。
    pub width_px: u32,
    /// 屏幕物理高度（像素）。
    pub height_px: u32,
    /// 屏幕最大刷新率（毫赫兹，例如 `60000` 表示 60 Hz）。
    pub refresh_mhz: u32,
    /// 屏幕像素密度（DPI）。
    pub density_dpi: u32,
}

/// 宿主运行时已暂存或可用的可选组件清单。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default, Serialize, Deserialize)]
#[serde(default)]
pub struct AvailableComponents {
    /// 是否存在 Wine Android 显示驱动（`wineandroid`）。
    pub wine_android: bool,
    /// 是否存在 Wine AAudio 音频驱动（`wineaaudio`）。
    pub wine_aaudio: bool,
    /// 是否已暂存 `cnc-ddraw` 的 `ddraw.dll`。
    pub cnc_ddraw: bool,
    /// 是否已暂存 32 位 DXVK 核心 DLL。
    pub dxvk_x86: bool,
    /// ARM64 原生 DXVK 后端及 dxgi、d3d11 代理是否齐备。
    pub dxvk_x86_native: bool,
    /// Native D3D8 bridge, library and x86 proxy readiness. Older probes omit it.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub dxvk_x86_native_d3d8: Option<bool>,
    /// Native D3D9 bridge, library and x86 proxy readiness. Older probes omit it.
    #[serde(skip_serializing_if = "Option::is_none")]
    pub dxvk_x86_native_d3d9: Option<bool>,
    /// 是否已暂存 64 位 DXVK 核心 DLL。
    pub dxvk_x64: bool,
    /// 是否已暂存 ARM64EC DXVK 组件。
    pub dxvk_arm64ec: bool,
    /// 32 位 DXMT PE 组件与 WineMetal 是否齐备。
    #[serde(default)]
    pub dxmt_x86: bool,
    /// ARM64 DXMT 桥、六个原生动态库与 x86 代理是否齐备。
    #[serde(default)]
    pub dxmt_x86_native: bool,
    /// x86 D3D8 代理及原生实现是否齐备，旧探针省略此项。
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub dxmt_x86_native_d3d8: Option<bool>,
    /// x86 D3D9 代理及原生实现是否齐备，旧探针省略此项。
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub dxmt_x86_native_d3d9: Option<bool>,
    /// 64 位 DXMT PE 组件与 WineMetal 是否齐备。
    #[serde(default)]
    pub dxmt_x64: bool,
    /// ARM64EC DXMT PE 组件与 WineMetal 是否齐备。
    #[serde(default)]
    pub dxmt_arm64ec: bool,
    /// WineMetal Unix 模块是否存在。
    #[serde(default)]
    pub dxmt_winemetal: bool,
    /// 是否已暂存 Mesa Turnip Vulkan ICD。
    pub turnip: bool,
    /// 是否已暂存 ARM64 原生 Wine Vulkan Unix 实现。
    pub wine_vulkan: bool,
    /// 是否已暂存 `libumeshu_vk_loader.so`。
    pub vk_loader: bool,
    /// MoltenVK ICD 清单与 `libMoltenVK.dylib` 是否齐备。
    pub moltenvk: bool,
    /// umeshu-display Vulkan 呈现层清单与 `libumeshu_display_vk_layer.dylib` 是否齐备。
    pub display_vk_layer: bool,
    /// 是否已暂存原生 OpenGL 桥接库（`libumeshu_gl.so`）。
    pub opengl_native: bool,
    /// 是否已暂存 Mesa Zink OpenGL-on-Vulkan 运行库。
    pub mesa_zink: bool,
    /// 是否已暂存 32 位 FEX WoW64 翻译器（`libwow64fex.dll`）。
    pub fex_wow64: bool,
    /// 是否已暂存 64 位 FEX ARM64EC 翻译器（`libarm64ecfex.dll`）。
    pub fex_arm64ec: bool,
}

/// Vulkan 驱动能力探测摘要。
#[derive(Debug, Clone, PartialEq, Eq, Default, Serialize, Deserialize)]
#[serde(default)]
pub struct VulkanCaps {
    /// Vulkan 物理设备名称。
    pub device_name: String,
    /// Vulkan API 版本号（编码同 `VK_MAKE_API_VERSION`）。
    pub api_version: u32,
    /// 驱动版本号。
    pub driver_version: u32,
    /// 是否支持 `shaderInt64`。
    pub shader_int64: bool,
    /// 是否支持 Android Hardware Buffer 外部内存扩展。
    pub external_memory_ahb: bool,
}

pub use umeshu_font::SystemFontInfo;

/// 宿主运行时探测提供的只读设备能力快照。
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
pub struct DeviceCaps {
    /// 模式版本号，固定为 [`LAUNCH_SCHEMA_VERSION`]。
    #[serde(default = "default_launch_schema_version")]
    pub schema_version: u32,
    /// 宿主操作系统平台。
    pub platform: Platform,
    /// 宿主 CPU 架构。
    pub host_arch: HostArch,
    /// SoC 型号（例如 `SM8550` / `SM8650`）。
    pub soc_model: String,
    /// GPU 名称（例如 `Adreno (TM) 740`）。
    pub gpu: String,
    /// Android API 等级（桌面平台通常为 `0`）。
    pub api_level: u32,
    /// 系统内存页大小（字节，例如 `4096` 或 `16384`）。
    pub page_size: u64,
    /// `/dev/kgsl-3d0` 是否可访问。
    pub kgsl_accessible: bool,
    /// 显示屏能力信息。
    pub display: DisplayCaps,
    /// 已暂存运行时组件可用性。
    pub available_components: AvailableComponents,
    /// 系统默认 Vulkan 驱动能力。
    pub system_vulkan: Option<VulkanCaps>,
    /// 随包 Turnip Vulkan 驱动能力。
    pub turnip_vulkan: Option<VulkanCaps>,
    /// 宿主系统字体列表。
    pub system_fonts: Vec<SystemFontInfo>,
}

impl Default for DeviceCaps {
    fn default() -> Self {
        Self {
            schema_version: LAUNCH_SCHEMA_VERSION,
            platform: Platform::Macos,
            host_arch: HostArch::Aarch64,
            soc_model: String::new(),
            gpu: String::new(),
            api_level: 0,
            page_size: 16384,
            kgsl_accessible: false,
            display: DisplayCaps::default(),
            available_components: AvailableComponents::default(),
            system_vulkan: None,
            turnip_vulkan: None,
            system_fonts: Vec::new(),
        }
    }
}

/// 暂存文件到 Wine prefix 时的写入方式。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum StageMode {
    /// 复制文件内容（适用于需要原子替换的 PE DLL）。
    Copy,
    /// 优先创建符号链接，失败时回退到复制（适用于只读字体文件）。
    SymlinkOrCopy,
}

/// 需要执行器从运行时资产或游戏/系统目录暂存到 prefix 内的文件声明。
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct StageFile {
    /// 逻辑资产标识（如 `dxvk/x32/d3d9.dll`、`dxvk/arm64ec/d3d11.dll`、`cnc-ddraw/ddraw.dll`、`game_font:...`、`system_font:...`）。
    pub asset_id: String,
    /// 目标文件在 prefix 内的相对路径。
    pub target_in_prefix: String,
    /// 暂存方式。
    pub mode: StageMode,
    /// 资产缺失时是否允许跳过而不中止启动。
    #[serde(default)]
    pub optional: bool,
}

/// 需要执行器直接生成并写入 prefix 内的文本文件声明。
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct WriteFile {
    /// 目标文件在 prefix 内的相对路径。
    pub target_in_prefix: String,
    /// 完整文件内容。
    pub contents: String,
    /// 目标文件已存在时是否允许覆盖。
    pub overwrite: bool,
}

/// Windows 注册表值类型。
#[derive(Debug, Clone, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(tag = "type", content = "value", rename_all = "snake_case")]
pub enum RegistryValue {
    /// `REG_SZ` 字符串值。
    String(String),
    /// `REG_DWORD` 32 位无符号整数。
    Dword(u32),
    /// `REG_MULTI_SZ` 多字符串数组。
    MultiSz(Vec<String>),
    /// 删除指定名称的值，缺失时跳过。
    Delete,
}

/// 需要导入到 Wine 注册表的单个键值声明。
#[derive(Debug, Clone, PartialEq, Eq, Hash, Serialize, Deserialize)]
pub struct RegistryEntry {
    /// 注册表项完整路径（例如 `HKEY_CURRENT_USER\Software\Wine\Drivers`）。
    pub path: String,
    /// 值名称。
    pub name: String,
    /// 值内容。
    pub value: RegistryValue,
}

/// 虚拟桌面尺寸与最大刷新率规划。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub struct DisplayPlan {
    /// 虚拟桌面宽度（像素）。
    pub virtual_width: u32,
    /// 虚拟桌面高度（像素）。
    pub virtual_height: u32,
    /// 目标最大刷新率（毫赫兹）。
    pub max_refresh_mhz: u32,
}

/// 宿主画面呈现与交互偏好规划。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
pub struct PresentationPlan {
    /// 画面缩放模式。
    pub scaling: ScalingMode,
    /// 超分辨率滤镜。
    pub upscaler: UpscalerMode,
    /// 屏幕方向偏好。
    pub orientation: Orientation,
    /// 触控输入模式。
    pub touch_mode: TouchMode,
    /// 视觉小说快进快捷键触发模式。
    #[serde(default)]
    pub fast_forward_mode: FastForwardMode,
}

/// 宿主 `SurfaceView` / 呈现层后端类型。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum SurfaceBackendKind {
    /// 宿主图像表面呈现，供 GDI、cnc-ddraw 和 macOS 离屏 OpenGL 使用。
    Cpu,
    /// Vulkan 交换链呈现，供 DXVK 和 Android OpenGL 使用。
    Vulkan,
    /// DXMT 的 Metal 呈现表面。
    Metal,
}

/// 运行期可动态调节的控制接口描述。
#[derive(Debug, Clone, PartialEq, Eq, Default, Serialize, Deserialize)]
pub struct LiveControlsPlan {
    /// prefix 内用于实时更新目标帧率的控制文件相对路径。
    pub target_fps_file: Option<String>,
    /// 启动时写入控制文件的初始目标帧率（`0` 表示不限帧）。
    pub initial_target_fps: Option<u32>,
    /// 当前图形链路是否支持运行期热更新帧率上限。
    pub supports_live_fps: bool,
}

/// 由 [`plan`] 生成的完整、确定性、平台无关启动方案。
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct LaunchPlan {
    /// 模式版本号，固定为 [`LAUNCH_SCHEMA_VERSION`]。
    #[serde(default = "default_launch_schema_version")]
    pub schema_version: u32,
    /// 目标 Wine prefix 标识符。
    pub prefix_id: String,
    /// 最终选定的可执行文件 CPU 架构。
    pub arch: ExecutableArch,
    /// 最终选定的图形呈现通路。
    pub graphics: GraphicsPath,
    /// Desktop CD-ROM image selected for drive D, relative to the game or absolute.
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub disc_image: Option<String>,
    /// 相对游戏根目录的目标主程序路径。
    pub executable: String,
    /// 相对游戏根目录的工作目录路径（根目录为 `"."`）。
    pub working_dir: String,
    /// 传递给游戏主程序的完整命令行参数列表。
    pub args: Vec<String>,
    /// 传给 Wine 进程的字面环境变量映射。
    pub env: BTreeMap<String, String>,
    /// 值需要由执行器按 prefix 根目录拼接为绝对路径的环境变量映射。
    pub prefix_env_paths: BTreeMap<String, String>,
    /// 需要暂存到 prefix 中的二进制或字体文件列表。
    pub stage_files: Vec<StageFile>,
    /// 需要直接写入 prefix 中的配置文件列表。
    pub write_files: Vec<WriteFile>,
    /// 需要导入 Wine 注册表的键值列表。
    pub registry: Vec<RegistryEntry>,
    /// 启动主程序之前在 Wine prefix 内执行的预处理命令列表。
    pub pre_commands: Vec<Vec<String>>,
    /// 虚拟桌面与刷新率规划。
    pub display: DisplayPlan,
    /// 宿主呈现与触控规划。
    pub presentation: PresentationPlan,
    /// 宿主呈现后端类型。
    pub surface_backend: SurfaceBackendKind,
    /// 是否启用 Turnip Vulkan 驱动。
    pub use_turnip: bool,
    /// 运行期实时控制通道描述。
    pub live_controls: LiveControlsPlan,
    /// 用于判断字体与驱动注册表是否需要重新导入的确定性摘要键。
    pub font_stamp_key: String,
    /// 规划过程中产生的非致命告警信息。
    pub warnings: Vec<String>,
}

/// 启动方案规划或校验失败错误。
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum LaunchError {
    /// 输入对象或启动方案声明了不支持的 `schema_version`。
    UnsupportedSchemaVersion {
        /// 出错的组件名称（如 `"game_facts"`、`"game_settings"`、`"device_caps"`、`"launch_plan"`）。
        component: &'static str,
        /// 实际传入的版本号。
        version: u32,
    },
    /// 路径字段违反相对路径或边界约束。
    InvalidPath {
        /// 字段名。
        field: String,
        /// 非法路径值。
        value: String,
        /// 拒绝原因。
        reason: &'static str,
    },
    /// 虚拟桌面分辨率无效（宽或高为 0）。
    InvalidDisplaySize {
        /// 宽度。
        width: u32,
        /// 高度。
        height: u32,
    },
    /// 所选游戏架构缺少完整的 DXMT 组件。
    DxmtUnavailable(ExecutableArch),
    /// `WINEDLLOVERRIDES` 语法非法。
    InvalidDllOverrides(String),
    /// 环境变量键或值非法。
    InvalidEnvEntry {
        /// 环境变量名。
        key: String,
        /// 拒绝原因。
        reason: &'static str,
    },
    /// 命令行参数非法。
    InvalidArgument(String),
    /// prefix 标识非法。
    InvalidPrefixId(String),
}

impl fmt::Display for LaunchError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::UnsupportedSchemaVersion { component, version } => {
                write!(f, "unsupported {component} schema_version {version}")
            }
            Self::InvalidPath {
                field,
                value,
                reason,
            } => write!(f, "invalid path for {field} ('{value}'): {reason}"),
            Self::InvalidDisplaySize { width, height } => {
                write!(f, "invalid virtual display size {width}x{height}")
            }
            Self::DxmtUnavailable(arch) => write!(f, "DXMT runtime unavailable for {arch:?}"),
            Self::InvalidDllOverrides(msg) => write!(f, "invalid WINEDLLOVERRIDES: {msg}"),
            Self::InvalidEnvEntry { key, reason } => {
                write!(f, "invalid environment entry '{key}': {reason}")
            }
            Self::InvalidArgument(msg) => write!(f, "invalid argument: {msg}"),
            Self::InvalidPrefixId(id) => write!(f, "invalid prefix_id '{id}'"),
        }
    }
}

impl std::error::Error for LaunchError {}

const DEFAULT_DISABLED_DLLS: &[&str] = &["mscoree", "mshtml", "winemenubuilder.exe"];

/// 合并只读识别事实、用户设置与宿主设备能力，生成并校验确定性的 [`LaunchPlan`]。
pub fn plan(
    facts: &GameFacts,
    settings: &GameSettings,
    caps: &DeviceCaps,
) -> Result<LaunchPlan, LaunchError> {
    plan_with_overrides(facts, settings, None, caps)
}

/// 校验并合并声明式覆盖项，再根据生效设置生成启动方案。
pub fn plan_with_overrides(
    facts: &GameFacts,
    settings: &GameSettings,
    overrides: Option<&LaunchOverrides>,
    caps: &DeviceCaps,
) -> Result<LaunchPlan, LaunchError> {
    if let Some(overrides) = overrides {
        overrides.validate()?;
    }
    if facts.schema_version != PROFILE_SCHEMA_VERSION {
        return Err(LaunchError::UnsupportedSchemaVersion {
            component: "game_facts",
            version: facts.schema_version,
        });
    }
    if settings.schema_version != PROFILE_SCHEMA_VERSION {
        return Err(LaunchError::UnsupportedSchemaVersion {
            component: "game_settings",
            version: settings.schema_version,
        });
    }
    if caps.schema_version != LAUNCH_SCHEMA_VERSION {
        return Err(LaunchError::UnsupportedSchemaVersion {
            component: "device_caps",
            version: caps.schema_version,
        });
    }

    let merged = overrides.map(|o| o.merge_settings(settings));
    let settings = merged.as_ref().unwrap_or(settings);

    let executable = settings
        .executable
        .as_deref()
        .unwrap_or(&facts.primary_executable)
        .to_string();
    let working_dir = settings
        .working_dir
        .as_deref()
        .unwrap_or(".")
        .to_string();
    let prefix_id = settings
        .prefix_id
        .as_deref()
        .unwrap_or("default")
        .to_string();

    let arch = resolve_arch(facts, settings);
    let effective_locale = locale::resolve_locale(facts, settings);
    validate::validate_dxmt_conf(&settings.dxmt_conf_overrides)?;

    let mut env = BTreeMap::new();
    let mut prefix_env_paths = BTreeMap::new();
    let mut stage_files = Vec::new();
    let mut write_files = Vec::new();
    let mut warnings = Vec::new();

    if !facts.missing_runtime_dlls.is_empty() {
        let mut runtimes = Vec::new();
        for (prefix, runtime) in [
            ("msvcr110", "Visual C++ 2012 Redistributable"),
            ("msvcp110", "Visual C++ 2012 Redistributable"),
            ("msxml3", "Microsoft XML Core Services (MSXML 3.0)"),
            ("msxml6", "Microsoft XML Core Services (MSXML 6.0)"),
            ("wmp", "Windows Media Player"),
            ("mfc42", "MFC42 (Visual C++ 6.0)"),
            ("mfc140", "MFC140 (Visual C++ 2015–2022 Redistributable)"),
            (
                "mscoree",
                ".NET CLR (enable mscoree and install the required .NET Framework)",
            ),
        ] {
            if facts
                .missing_runtime_dlls
                .iter()
                .any(|dll| dll.starts_with(prefix))
                && !runtimes.contains(&runtime)
            {
                runtimes.push(runtime);
            }
        }
        let mut message = format!(
            "No game-local copy found for {}. Wine or the prefix may already provide these imports.",
            facts.missing_runtime_dlls.join(", ")
        );
        if !runtimes.is_empty() {
            message.push_str(&format!(
                " If loading fails, check {} in this prefix and match the importing program's architecture.",
                runtimes.join(", ")
            ));
        }
        warnings.push(message);
    }

    // 1. 区域与代码页环境变量
    locale::apply_locale_env(effective_locale, &mut env);

    // 2. WINEDEBUG
    env.insert(
        "WINEDEBUG".to_string(),
        settings
            .wine_debug
            .clone()
            .unwrap_or_else(|| "-all,err+all".to_string()),
    );

    // 3. ARM64 宿主的 FEX 翻译器与环境变量
    if caps.host_arch == HostArch::Aarch64 {
        apply_arm64_fex(
            facts,
            settings,
            caps,
            arch,
            &mut env,
            &mut stage_files,
            &mut warnings,
        );
    }

    // 4. 按宿主能力选择 Direct3D 实现，保留跨位数启动器所需的组件。
    let mut graphics_path = graphics::resolve_graphics_path(facts, settings);
    let components = &caps.available_components;
    let has_dxmt = graphics::dxmt::variant(arch, caps).is_some();
    if settings.graphics_override == umeshu_profile::GraphicsOverride::Auto
        && graphics_path == GraphicsPath::DxvkVulkan
        && caps.platform == Platform::Macos
        && caps.host_arch == HostArch::Aarch64
        && has_dxmt
    {
        graphics_path = GraphicsPath::DxmtMetal;
    }
    if graphics_path == GraphicsPath::DxmtMetal && caps.platform == Platform::Android {
        warnings.push("DXMT requires macOS Metal; using DXVK on Android".into());
        graphics_path = GraphicsPath::DxvkVulkan;
    }
    if graphics_path == GraphicsPath::DxmtMetal && !has_dxmt {
        return Err(LaunchError::DxmtUnavailable(arch));
    }
    let gfx = graphics::plan_graphics(graphics_path, arch, facts, settings, caps);
    let mut live_controls = gfx.live_controls;
    if live_controls.initial_target_fps.is_none() && settings.frame_rate_cap.is_some() {
        live_controls.initial_target_fps =
            Some(graphics::effective_fps_cap(settings.frame_rate_cap));
    }
    env.extend(gfx.env);
    prefix_env_paths.extend(gfx.prefix_env_paths);
    stage_files.extend(gfx.stage_files);
    write_files.extend(gfx.write_files);
    warnings.extend(gfx.warnings);

    // A GDI launcher may create a Vulkan child or load Vulkan after its first frame.
    let macos_host = caps.platform == Platform::Macos
        && settings.env_overrides.get("UMESHU_MACOS_PRESENT").is_some_and(|v| v == "host");
    if caps.platform == Platform::Macos
        && (gfx.surface_backend == SurfaceBackendKind::Vulkan
            || (macos_host && components.moltenvk && components.display_vk_layer))
    {
        if caps.available_components.moltenvk {
            env.insert("UMESHU_MOLTENVK".into(), "1".into());
        } else {
            warnings.push("Bundled MoltenVK is not staged".into());
        }
        if caps.available_components.display_vk_layer {
            env.insert(
                "VK_INSTANCE_LAYERS".into(),
                "VK_LAYER_UMESHU_display".into(),
            );
            env.insert(
                "UMESHU_DISPLAY_UPSCALER".into(),
                settings.upscaler.as_str().into(),
            );
            env.insert("UMESHU_DISPLAY_DEDUP".into(), "1".into());
        }
    }

    // 5. 字面 DLL 规则替换基础规则，外部逐项覆盖始终最后生效。
    if !settings.env_overrides.contains_key("WINEDLLOVERRIDES") {
        let user_dlls = settings
            .dll_overrides
            .iter()
            .chain(overrides.into_iter().flat_map(|o| &o.dll_overrides));
        let dlls = build_winedlloverrides(&facts.proxy_dlls, &gfx.backend_dll_overrides, user_dlls);
        env.insert("WINEDLLOVERRIDES".into(), dlls);
    }

    // 6. 字体与 Wine 驱动注册表规划
    let mut font_plan = fonts::plan_fonts_and_drivers(facts, settings, caps, effective_locale);
    locale::set_windows_version(
        &mut font_plan.registry,
        settings.windows_version.as_deref().unwrap_or("auto"),
    );
    let font_stamp_key = fonts::stamp_key(&font_plan.stage_files, &font_plan.registry);
    stage_files.extend(font_plan.stage_files);

    // 7. 组装命令行参数（Unity 专用参数 + 用户附加参数）
    let args = build_args(facts, settings);

    // 8. 虚拟桌面尺寸与呈现偏好
    let display = resolve_display_plan(settings, caps);
    let presentation = PresentationPlan {
        scaling: settings.scaling,
        upscaler: settings.upscaler,
        orientation: settings.orientation,
        touch_mode: settings.touch_mode,
        fast_forward_mode: settings.fast_forward_mode,
    };

    // 9. 用户自定义环境变量覆盖（最后生效）
    for (key, value) in &settings.env_overrides {
        prefix_env_paths.remove(key);
        let value = match overrides {
            Some(o) if key == "WINEDLLOVERRIDES" => o.merge_dll_spec(value)?,
            _ => value.clone(),
        };
        env.insert(key.clone(), value);
    }

    let mut plan = LaunchPlan {
        schema_version: LAUNCH_SCHEMA_VERSION,
        prefix_id,
        arch,
        graphics: graphics_path,
        disc_image: (if settings.disc_images.is_empty() {
            &facts.disc_images
        } else {
            &settings.disc_images
        })
        .iter()
        .find(|p| p.to_ascii_lowercase().ends_with(".iso"))
        .cloned(),
        executable,
        working_dir,
        args,
        env,
        prefix_env_paths,
        stage_files,
        write_files,
        registry: font_plan.registry,
        pre_commands: Vec::new(),
        display,
        presentation,
        surface_backend: gfx.surface_backend,
        use_turnip: gfx.use_turnip,
        live_controls,
        font_stamp_key,
        warnings,
    };

    if let Some(overrides) = overrides {
        overrides.append_extras(&mut plan);
    }
    validate_plan(&plan)?;
    Ok(plan)
}

fn resolve_arch(facts: &GameFacts, settings: &GameSettings) -> ExecutableArch {
    if let Some(ref custom_exe) = settings.executable
        && let Some(candidate) = facts
            .executables
            .iter()
            .find(|c| c.rel_path.eq_ignore_ascii_case(custom_exe))
        && let Some(arch) = candidate.arch
    {
        return arch;
    }
    facts.arch
}

fn apply_arm64_fex(
    facts: &GameFacts,
    settings: &GameSettings,
    caps: &DeviceCaps,
    arch: ExecutableArch,
    env: &mut BTreeMap<String, String>,
    stage_files: &mut Vec<StageFile>,
    warnings: &mut Vec<String>,
) {
    let has_x86_guest = arch == ExecutableArch::X86
        || facts
            .executables
            .iter()
            .any(|candidate| candidate.arch == Some(ExecutableArch::X86));

    // 即使 2D 视觉小说在 Wine 中也存在主线程、加载线程、音频混音与 DXVK 多线程争抢 32 位 heap.cs；
    // 关闭 TSO 会导致 ARM64 弱内存序下 RtlWaitOnAddress 丢唤醒，因此 Auto 默认开启 TSO，
    // 同时配合 ARMv8.3+ 半屏障 TSO 与关闭向量/memcpy TSO、开启 Multiblock 兼顾图像解码性能。
    let tso_enabled = match settings.fex_tso {
        TriState::On | TriState::Auto => true,
        TriState::Off => false,
    };
    env.insert(
        "FEX_TSOENABLED".to_string(),
        if tso_enabled { "1" } else { "0" }.to_string(),
    );
    env.insert("FEX_MULTIBLOCK".to_string(), "1".to_string());
    if tso_enabled {
        env.insert("FEX_HALFBARRIERTSOENABLED".to_string(), "1".to_string());
        env.insert("FEX_VECTORTSOENABLED".to_string(), "0".to_string());
        env.insert("FEX_MEMCPYSETTSOENABLED".to_string(), "0".to_string());
    }

    match settings.fex_x87_reduced_precision {
        TriState::On => {
            env.insert("FEX_X87REDUCEDPRECISION".to_string(), "1".to_string());
        }
        TriState::Off => {
            env.insert("FEX_X87REDUCEDPRECISION".to_string(), "0".to_string());
        }
        TriState::Auto => {
            if has_x86_guest {
                env.insert("FEX_X87REDUCEDPRECISION".to_string(), "1".to_string());
            }
        }
    }

    if caps.available_components.fex_wow64 {
        stage_files.push(StageFile {
            asset_id: "fex/libwow64fex.dll".to_string(),
            target_in_prefix: "drive_c/windows/system32/xtajit.dll".to_string(),
            mode: StageMode::Copy,
            optional: arch != ExecutableArch::X86,
        });
    } else if has_x86_guest {
        warnings.push("FEX WoW64 translator (libwow64fex.dll) is not staged".to_string());
    }

    if caps.available_components.fex_arm64ec {
        stage_files.push(StageFile {
            asset_id: "fex/libarm64ecfex.dll".to_string(),
            target_in_prefix: "drive_c/windows/system32/xtajit64.dll".to_string(),
            mode: StageMode::Copy,
            optional: arch != ExecutableArch::X64,
        });
    } else if arch == ExecutableArch::X64 {
        warnings.push("FEX ARM64EC translator (libarm64ecfex.dll) is not staged".to_string());
    }
}

fn upsert_dll(ordered: &mut Vec<(String, String)>, name: &str, mode: &str) {
    let name = name.trim().to_ascii_lowercase();
    if let Some((_, existing)) = ordered.iter_mut().find(|(n, _)| n == &name) {
        mode.trim().clone_into(existing);
    } else {
        ordered.push((name, mode.trim().into()));
    }
}

fn build_winedlloverrides<'a>(
    proxy_dlls: &[String],
    backend_overrides: &[(String, String)],
    user_overrides: impl Iterator<Item = (&'a String, &'a String)>,
) -> String {
    let mut ordered = Vec::new();
    for proxy in proxy_dlls {
        upsert_dll(&mut ordered, proxy, "n,b");
    }
    for (dll, mode) in backend_overrides {
        upsert_dll(&mut ordered, dll, mode);
    }
    let mut disabled = DEFAULT_DISABLED_DLLS.to_vec();
    for (dlls, mode) in user_overrides {
        for dll in dlls.split(',') {
            disabled.retain(|name| !name.eq_ignore_ascii_case(dll.trim()));
            upsert_dll(&mut ordered, dll, mode);
        }
    }
    ordered.retain(|(name, _)| !disabled.contains(&name.as_str()));

    let mut parts: Vec<String> = ordered
        .into_iter()
        .map(|(name, mode)| format!("{name}={mode}"))
        .collect();
    if !disabled.is_empty() {
        parts.push(format!("{}=d", disabled.join(",")));
    }
    parts.join(";")
}

fn build_args(facts: &GameFacts, settings: &GameSettings) -> Vec<String> {
    let mut args = Vec::new();

    if matches!(
        facts.engine,
        EngineKind::UnityMono | EngineKind::UnityIl2Cpp
    ) {
        if !settings
            .extra_args
            .iter()
            .any(|a| a.eq_ignore_ascii_case("-force-d3d11"))
        {
            args.push("-force-d3d11".to_string());
        }

        if let Some(res) = settings.game_resolution
            && res.width > 0
            && res.height > 0
            && !settings.extra_args.iter().any(|a| {
                a.eq_ignore_ascii_case("-screen-width") || a.eq_ignore_ascii_case("-screen-height")
            })
        {
            args.push("-screen-width".to_string());
            args.push(res.width.to_string());
            args.push("-screen-height".to_string());
            args.push(res.height.to_string());
        }

        if !settings
            .extra_args
            .iter()
            .any(|a| a.eq_ignore_ascii_case("-screen-fullscreen"))
        {
            match settings.window_mode {
                WindowMode::Auto => {}
                WindowMode::Windowed => {
                    args.push("-screen-fullscreen".to_string());
                    args.push("0".to_string());
                }
                WindowMode::Fullscreen => {
                    args.push("-screen-fullscreen".to_string());
                    args.push("1".to_string());
                }
            }
        }
    }

    args.extend(settings.extra_args.iter().cloned());
    args
}

/// 按用户 `virtual_desktop` 设置与宿主屏幕能力解析虚拟桌面尺寸及最大刷新率。
///
/// 规则在 Android 与 macOS 间完全一致：
/// - 显式指定 `settings.virtual_desktop` 时直接使用其宽高；
/// - 否则若 `caps.display` 具有非零像素尺寸，则按横屏归一化并钳位至不小于 `1920x1080`；
/// - 无显示器或尺寸为零时采用确定性的 `1920x1080`；
/// - 刷新率取 `caps.display.refresh_mhz`，为零时默认 `60_000` mHz。
#[must_use]
pub fn resolve_display_plan(settings: &GameSettings, caps: &DeviceCaps) -> DisplayPlan {
    let (virtual_width, virtual_height) = if let Some(res) = settings.virtual_desktop {
        (res.width, res.height)
    } else if caps.display.width_px > 0 && caps.display.height_px > 0 {
        let land_w = caps.display.width_px.max(caps.display.height_px);
        let land_h = caps.display.width_px.min(caps.display.height_px);
        (land_w.max(1920), land_h.max(1080))
    } else {
        (1920, 1080)
    };

    let max_refresh_mhz = if caps.display.refresh_mhz > 0 {
        caps.display.refresh_mhz
    } else {
        60_000
    };

    DisplayPlan {
        virtual_width,
        virtual_height,
        max_refresh_mhz,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::BTreeSet;
    use umeshu_profile::{
        AudioDriver, BundledConfigs, ExecutableCandidate, FontSmoothing, GraphicsOverride,
        Resolution, TextLocale,
    };

    fn android_caps() -> DeviceCaps {
        DeviceCaps {
            schema_version: LAUNCH_SCHEMA_VERSION,
            platform: Platform::Android,
            host_arch: HostArch::Aarch64,
            soc_model: "SM8550".to_string(),
            gpu: "Adreno (TM) 740".to_string(),
            api_level: 34,
            page_size: 4096,
            kgsl_accessible: true,
            display: DisplayCaps {
                width_px: 1080,
                height_px: 2400,
                refresh_mhz: 120_000,
                density_dpi: 440,
            },
            available_components: AvailableComponents {
                wine_android: true,
                wine_aaudio: true,
                cnc_ddraw: true,
                dxvk_x86: true,
                dxvk_x86_native: false,
                dxvk_x64: true,
                dxvk_arm64ec: false,
                turnip: true,
                wine_vulkan: true,
                vk_loader: true,
                opengl_native: true,
                mesa_zink: true,
                fex_wow64: true,
                fex_arm64ec: true,
                ..Default::default()
            },
            system_vulkan: Some(VulkanCaps {
                device_name: "Adreno (TM) 740".to_string(),
                api_version: 0x0040_3000,
                driver_version: 1,
                shader_int64: false,
                external_memory_ahb: true,
            }),
            turnip_vulkan: Some(VulkanCaps {
                device_name: "Turnip Adreno (TM) 740".to_string(),
                api_version: 0x0040_3000,
                driver_version: 2,
                shader_int64: true,
                external_memory_ahb: true,
            }),
            system_fonts: vec![
                SystemFontInfo {
                    path: "/system/fonts/Roboto-Regular.ttf".to_string(),
                    file_name: "Roboto-Regular.ttf".to_string(),
                    families: vec!["Roboto".to_string()],
                    is_latin_fallback: true,
                },
                SystemFontInfo {
                    path: "/system/fonts/NotoSansCJK-Regular.ttc".to_string(),
                    file_name: "NotoSansCJK-Regular.ttc".to_string(),
                    families: vec![
                        "Noto Sans CJK JP".to_string(),
                        "Noto Sans CJK SC".to_string(),
                        "Noto Sans CJK TC".to_string(),
                    ],
                    is_latin_fallback: false,
                },
            ],
        }
    }

    fn base_facts(engine: EngineKind, arch: ExecutableArch, graphics: GraphicsPath) -> GameFacts {
        GameFacts {
            schema_version: PROFILE_SCHEMA_VERSION,
            primary_executable: "game.exe".to_string(),
            executables: vec![
                ExecutableCandidate {
                    rel_path: "game.exe".to_string(),
                    arch: Some(arch),
                    score: 60,
                },
                ExecutableCandidate {
                    rel_path: "bin/alt64.exe".to_string(),
                    arch: Some(ExecutableArch::X64),
                    score: 10,
                },
            ],
            arch,
            engine,
            engine_version: None,
            archive_formats: vec![],
            detected_locale: TextLocale::JapaneseShiftJis,
            recommended_graphics: graphics,
            proxy_dlls: vec!["version".to_string()],
            bundled_fonts: vec!["fonts/My Custom Font.ttf".to_string()],
            bundled_configs: BundledConfigs::default(),
            missing_runtime_dlls: Vec::new(),
            disc_images: vec![],
        }
    }

    #[test]
    fn plans_gdi_dirty_surface() {
        let facts = base_facts(
            EngineKind::GenericWindows,
            ExecutableArch::X86,
            GraphicsPath::GdiDirtySurface,
        );
        let plan = plan(&facts, &GameSettings::default(), &android_caps()).unwrap();
        assert_eq!(plan.graphics, GraphicsPath::GdiDirtySurface);
        assert_eq!(plan.surface_backend, SurfaceBackendKind::Cpu);
        assert!(!plan.use_turnip);
        assert!(!plan.live_controls.supports_live_fps);
        assert_eq!(
            plan.env.get("WINEDLLOVERRIDES").map(String::as_str),
            Some("version=n,b;mscoree,mshtml,winemenubuilder.exe=d")
        );
        assert_eq!(plan.env.get("FEX_TSOENABLED").map(String::as_str), Some("1"));
        assert_eq!(
            plan.env.get("FEX_HALFBARRIERTSOENABLED").map(String::as_str),
            Some("1")
        );
        assert_eq!(
            plan.env.get("FEX_VECTORTSOENABLED").map(String::as_str),
            Some("0")
        );
        assert_eq!(
            plan.env.get("FEX_MEMCPYSETTSOENABLED").map(String::as_str),
            Some("0")
        );
        assert_eq!(plan.env.get("FEX_MULTIBLOCK").map(String::as_str), Some("1"));
        assert_eq!(
            plan.env.get("FEX_X87REDUCEDPRECISION").map(String::as_str),
            Some("1")
        );
        assert_eq!(plan.display.virtual_width, 2400);
        assert_eq!(plan.display.virtual_height, 1080);
        assert_eq!(plan.display.max_refresh_mhz, 120_000);
    }

    #[test]
    fn plans_cnc_ddraw_without_and_with_bundled_ini_and_overrides() {
        // 1. 无随包 ddraw.ini
        let facts = base_facts(
            EngineKind::Kirikiri,
            ExecutableArch::X86,
            GraphicsPath::CncDdraw,
        );
        let settings = GameSettings {
            frame_rate_cap: Some(45),
            window_mode: WindowMode::Fullscreen,
            game_resolution: Some(Resolution {
                width: 1280,
                height: 720,
            }),
            ..GameSettings::default()
        };
        let p = plan(&facts, &settings, &android_caps()).unwrap();
        assert_eq!(p.graphics, GraphicsPath::CncDdraw);
        assert_eq!(p.surface_backend, SurfaceBackendKind::Cpu);
        assert_eq!(p.env.get("FEX_TSOENABLED").map(String::as_str), Some("1"));
        assert_eq!(
            p.env.get("WINEDLLOVERRIDES").map(String::as_str),
            Some("version=n,b;ddraw=n,b;mscoree,mshtml,winemenubuilder.exe=d")
        );
        assert!(
            p.stage_files
                .iter()
                .any(|s| s.asset_id == "cnc-ddraw/ddraw.dll"
                    && s.target_in_prefix == "umeshu-overrides/ddraw.dll")
        );
        assert!(
            p.stage_files
                .iter()
                .any(|s| s.asset_id == "cnc-ddraw/ddraw.dll"
                    && s.target_in_prefix == "drive_c/windows/syswow64/ddraw.dll")
        );
        let ini = p
            .write_files
            .iter()
            .find(|w| w.target_in_prefix == "umeshu-overrides/ddraw.ini")
            .expect("ddraw.ini must be written");
        assert!(ini.contents.contains("maxfps=45"));
        assert!(ini.contents.contains("singlecpu=false"));
        assert!(ini.contents.contains("windowed=false"));
        assert!(ini.contents.contains("fullscreen=true"));
        assert!(ini.contents.contains("width=1280"));
        assert!(ini.contents.contains("height=720"));
        assert!(
            p.write_files
                .iter()
                .any(|w| w.target_in_prefix == "drive_c/windows/syswow64/ddraw.ini")
        );

        // 2. 带随包 ddraw.ini，且不限帧 (0)，确保补全 singlecpu=false 并更新 maxfps=0
        let mut facts_with_ini = facts;
        facts_with_ini.bundled_configs = BundledConfigs {
            has_ddraw_ini: true,
            has_dxvk_conf: false,
            ddraw_ini_content: Some("[ddraw]\nrenderer=gdi\nmaxfps=60\n".to_string()),
        };
        let settings_unlim = GameSettings {
            frame_rate_cap: Some(0),
            ..GameSettings::default()
        };
        let p2 = plan(&facts_with_ini, &settings_unlim, &android_caps()).unwrap();
        let ini2 = p2
            .write_files
            .iter()
            .find(|w| w.target_in_prefix == "umeshu-overrides/ddraw.ini")
            .unwrap();
        assert!(ini2.contents.contains("singlecpu=false"));
        assert!(ini2.contents.contains("maxfps=0"));
        assert!(ini2.contents.contains("renderer=gdi"));
    }

    #[test]
    fn ddraw_fps_only_changes_the_ddraw_section() {
        let mut facts = base_facts(
            EngineKind::Kirikiri,
            ExecutableArch::X86,
            GraphicsPath::CncDdraw,
        );
        facts.bundled_configs.ddraw_ini_content = Some(
            "[other]\r\nmaxfps=10\r\n[DDraw]\r\n MaxFPS =60\r\nsinglecpu=false\r\n[game]\r\nmaxfps=25\r\n".into(),
        );
        let base = plan(&facts, &GameSettings::default(), &android_caps()).unwrap();
        let overrides = LaunchOverrides {
            frame_rate_cap: Some(45),
            ..Default::default()
        };
        let updated = apply_overrides(base, &overrides).unwrap();
        let planned = plan_with_overrides(
            &facts,
            &GameSettings::default(),
            Some(&overrides),
            &android_caps(),
        )
        .unwrap();
        assert_eq!(planned, updated);
        assert_eq!(updated.write_files.len(), 2);
        for ini in &updated.write_files {
            assert_eq!(
                ini.contents,
                "[other]\r\nmaxfps=10\r\n[DDraw]\r\n MaxFPS =45\r\nsinglecpu=false\r\n[game]\r\nmaxfps=25\r\n"
            );
        }
    }

    #[test]
    fn android_system_vulkan_uses_dxvk_limiter() {
        let facts = base_facts(
            EngineKind::Artemis,
            ExecutableArch::X86,
            GraphicsPath::DxvkVulkan,
        );
        let settings = GameSettings {
            turnip: TriState::Off,
            frame_rate_cap: Some(45),
            ..Default::default()
        };
        let p = plan(&facts, &settings, &android_caps()).unwrap();
        assert!(!p.live_controls.supports_live_fps);
        assert!(!p.env.contains_key("UMESHU_TARGET_FPS"));
        let conf = p
            .write_files
            .iter()
            .find(|w| w.target_in_prefix == "dxvk.conf")
            .unwrap();
        assert!(conf.contents.contains("d3d9.maxFrameRate = 45\n"));
        assert!(conf.contents.contains("dxgi.maxFrameRate = 45\n"));
    }

    #[test]
    fn premerged_settings_drive_arguments_dll_rules_and_generated_files() {
        let facts = base_facts(
            EngineKind::UnityMono,
            ExecutableArch::X86,
            GraphicsPath::DxvkVulkan,
        );
        let settings = GameSettings {
            windows_version: Some("win7".into()),
            prefix_id: Some("base".into()),
            extra_args: vec!["--first".into()],
            dll_overrides: BTreeMap::from([("mscoree,version".into(), "b".into())]),
            dxvk_conf_overrides: BTreeMap::from([("dxgi.maxFrameRate".into(), "30".into())]),
            ..Default::default()
        };
        let overrides = LaunchOverrides {
            windows_version: Some("auto".into()),
            prefix_id: Some("custom".into()),
            extra_args: vec!["-force-d3d11".into()],
            env_overrides: BTreeMap::from([("DXVK_CONFIG_FILE".into(), "/custom.conf".into())]),
            dll_overrides: BTreeMap::from([("MSCOREE".into(), "n,b".into())]),
            upscaler: Some(UpscalerMode::Fsr1),
            frame_rate_cap: Some(45),
            ..Default::default()
        };
        let p = plan_with_overrides(&facts, &settings, Some(&overrides), &macos_caps()).unwrap();
        assert_eq!(p.args, ["--first", "-force-d3d11"]);
        assert_eq!(p.prefix_id, "custom");
        assert_eq!(p.env["DXVK_CONFIG_FILE"], "/custom.conf");
        assert!(!p.prefix_env_paths.contains_key("DXVK_CONFIG_FILE"));
        let dlls = &p.env["WINEDLLOVERRIDES"];
        assert!(dlls.contains("version=b"));
        assert!(dlls.contains("mscoree=n,b"));
        assert_eq!(dlls.matches("mscoree").count(), 1);
        assert_eq!(p.env["UMESHU_DISPLAY_UPSCALER"], "fsr1");
        let conf = p
            .write_files
            .iter()
            .find(|f| f.target_in_prefix == "dxvk.conf")
            .unwrap();
        assert!(conf.contents.contains("d3d9.maxFrameRate = 45\n"));
        assert!(conf.contents.contains("dxgi.maxFrameRate = 30\n"));
        let default = plan(&facts, &GameSettings::default(), &macos_caps()).unwrap();
        assert_eq!(p.font_stamp_key, default.font_stamp_key);
        assert_eq!(p.registry, default.registry);
        assert!(
            p.registry
                .iter()
                .any(|e| e.name == "Version" && e.value == RegistryValue::Delete)
        );

        let android =
            plan_with_overrides(&facts, &settings, Some(&overrides), &android_caps()).unwrap();
        assert_eq!(android.env["UMESHU_TARGET_FPS"], "45");
        assert!(
            android
                .write_files
                .iter()
                .any(|f| f.target_in_prefix == "umeshu-target-fps" && f.contents == "45\n")
        );
    }

    #[test]
    fn plans_dxvk_turnip_modes_fps_and_conf_overrides() {
        let facts = base_facts(
            EngineKind::UnityIl2Cpp,
            ExecutableArch::X64,
            GraphicsPath::DxvkVulkan,
        );
        let mut dxvk_overrides = BTreeMap::new();
        dxvk_overrides.insert("dxgi.syncInterval".to_string(), "0".to_string());
        dxvk_overrides.insert("dxvk.latencySleep".to_string(), "True".to_string());

        let settings = GameSettings {
            frame_rate_cap: Some(30),
            dxvk_conf_overrides: dxvk_overrides,
            game_resolution: Some(Resolution {
                width: 1920,
                height: 1080,
            }),
            window_mode: WindowMode::Windowed,
            ..GameSettings::default()
        };

        let p = plan(&facts, &settings, &android_caps()).unwrap();
        assert_eq!(p.surface_backend, SurfaceBackendKind::Vulkan);
        assert!(p.use_turnip);
        assert!(!p.env.contains_key("TU_DEBUG"));
        assert!(!p.env.contains_key("FD_DEV_FEATURES"));
        assert_eq!(p.env.get("UMESHU_TARGET_FPS").map(String::as_str), Some("30"));
        assert_eq!(p.env.get("DXVK_LOG_PATH").map(String::as_str), Some("none"));
        assert_eq!(p.env.get("DXVK_LOG_LEVEL").map(String::as_str), Some("warn"));
        assert_eq!(
            p.prefix_env_paths.get("DXVK_CONFIG_FILE").map(String::as_str),
            Some("dxvk.conf")
        );
        for key in ["DXVK_STATE_CACHE_PATH", "DXVK_SHADER_CACHE_PATH"] {
            assert_eq!(p.prefix_env_paths[key], "dxvk-cache");
        }
        assert_eq!(
            p.prefix_env_paths
                .get("MESA_SHADER_CACHE_DIR")
                .map(String::as_str),
            Some("mesa-cache")
        );
        assert_eq!(
            p.env.get("MESA_SHADER_CACHE_DISABLE").map(String::as_str),
            Some("false")
        );
        assert_eq!(
            p.env.get("MESA_DISK_CACHE_SINGLE_FILE").map(String::as_str),
            Some("true")
        );
        assert_eq!(
            p.env.get("MESA_SHADER_CACHE_MAX_SIZE").map(String::as_str),
            Some("256M")
        );
        assert_eq!(
            p.prefix_env_paths
                .get("UMESHU_TARGET_FPS_FILE")
                .map(String::as_str),
            Some("umeshu-target-fps")
        );
        assert!(p.live_controls.supports_live_fps);
        assert_eq!(p.live_controls.initial_target_fps, Some(30));
        assert_eq!(
            p.args,
            vec![
                "-force-d3d11",
                "-screen-width",
                "1920",
                "-screen-height",
                "1080",
                "-screen-fullscreen",
                "0"
            ]
        );
        // X64 自动模式下不设置 FEX_X87REDUCEDPRECISION
        assert!(!p.env.contains_key("FEX_X87REDUCEDPRECISION"));

        let conf = p
            .write_files
            .iter()
            .find(|w| w.target_in_prefix == "dxvk.conf")
            .unwrap();
        assert!(conf.contents.starts_with("# umeshu-managed-v2\n"));
        assert!(conf.contents.contains("d3d9.maxFrameRate = 0\n"));
        assert!(conf.contents.contains("dxvk.latencySleep = True\n"));
        assert!(conf.contents.contains("dxgi.syncInterval = 0\n"));

        let fps_file = p
            .write_files
            .iter()
            .find(|w| w.target_in_prefix == "umeshu-target-fps")
            .unwrap();
        assert_eq!(fps_file.contents, "30\n");

        // Turnip Off 关闭 Turnip 与 live_controls
        let p_off = plan(
            &facts,
            &GameSettings {
                turnip: TriState::Off,
                ..GameSettings::default()
            },
            &android_caps(),
        )
        .unwrap();
        assert!(!p_off.use_turnip);
        assert!(!p_off.live_controls.supports_live_fps);
        assert!(!p_off.env.contains_key("TU_DEBUG"));

        // Turnip On 在组件缺失时强制开启并发出告警
        let mut no_turnip_caps = android_caps();
        no_turnip_caps.available_components.turnip = false;
        let p_forced = plan(
            &facts,
            &GameSettings {
                turnip: TriState::On,
                turnip_debug: Some("sysmem,noubwc".to_string()),
                frame_rate_cap: Some(0),
                ..GameSettings::default()
            },
            &no_turnip_caps,
        )
        .unwrap();
        assert!(p_forced.use_turnip);
        assert_eq!(
            p_forced.env.get("TU_DEBUG").map(String::as_str),
            Some("sysmem,noubwc")
        );

        let mut no_wine_vulkan_caps = android_caps();
        no_wine_vulkan_caps.available_components.wine_vulkan = false;
        let p_auto_without_native_winevulkan = plan(
            &facts,
            &GameSettings::default(),
            &no_wine_vulkan_caps,
        )
        .unwrap();
        assert!(!p_auto_without_native_winevulkan.use_turnip);
        assert_eq!(
            p_forced.env.get("UMESHU_TARGET_FPS").map(String::as_str),
            Some("0")
        );
        assert!(p_forced.warnings.iter().any(|w| w.contains("turnip=on")));
    }

    #[test]
    fn resolves_virtual_desktop_auto_and_fixed() {
        let facts = base_facts(
            EngineKind::Kirikiri,
            ExecutableArch::X86,
            GraphicsPath::CncDdraw,
        );
        // 小屏幕自动钳位到最小 1920x1080
        let mut small_caps = android_caps();
        small_caps.display = DisplayCaps {
            width_px: 720,
            height_px: 1280,
            refresh_mhz: 0,
            density_dpi: 320,
        };
        let auto_plan = plan(&facts, &GameSettings::default(), &small_caps).unwrap();
        assert_eq!(auto_plan.display.virtual_width, 1920);
        assert_eq!(auto_plan.display.virtual_height, 1080);
        assert_eq!(auto_plan.display.max_refresh_mhz, 60_000);

        // 显式指定 1280x720
        let fixed_plan = plan(
            &facts,
            &GameSettings {
                virtual_desktop: Some(Resolution {
                    width: 1280,
                    height: 720,
                }),
                ..GameSettings::default()
            },
            &android_caps(),
        )
        .unwrap();
        assert_eq!(fixed_plan.display.virtual_width, 1280);
        assert_eq!(fixed_plan.display.virtual_height, 720);
        assert_eq!(fixed_plan.display.max_refresh_mhz, 120_000);
    }

    #[test]
    fn resolve_display_plan_unifies_macos_retina_portrait_small_and_headless() {
        let make_caps = |width_px, height_px, refresh_mhz| DeviceCaps {
            platform: Platform::Macos,
            host_arch: HostArch::Aarch64,
            display: DisplayCaps {
                width_px,
                height_px,
                refresh_mhz,
                density_dpi: 144,
            },
            ..DeviceCaps::default()
        };

        // Retina ProMotion (e.g. 14" MacBook Pro backing pixels @ 120 Hz)
        assert_eq!(
            resolve_display_plan(&GameSettings::default(), &make_caps(3024, 1964, 120_000)),
            DisplayPlan {
                virtual_width: 3024,
                virtual_height: 1964,
                max_refresh_mhz: 120_000,
            }
        );

        // Portrait external monitor normalizes to landscape
        assert_eq!(
            resolve_display_plan(&GameSettings::default(), &make_caps(1440, 2560, 144_000)),
            DisplayPlan {
                virtual_width: 2560,
                virtual_height: 1440,
                max_refresh_mhz: 144_000,
            }
        );

        // Small screen floors to 1920x1080 while keeping screen refresh
        assert_eq!(
            resolve_display_plan(&GameSettings::default(), &make_caps(1440, 900, 75_000)),
            DisplayPlan {
                virtual_width: 1920,
                virtual_height: 1080,
                max_refresh_mhz: 75_000,
            }
        );

        // Headless / automation zero caps are deterministic 1920x1080 @ 60 Hz
        assert_eq!(
            resolve_display_plan(&GameSettings::default(), &make_caps(0, 0, 0)),
            DisplayPlan {
                virtual_width: 1920,
                virtual_height: 1080,
                max_refresh_mhz: 60_000,
            }
        );

        // Explicit virtual_desktop overrides size while retaining screen refresh rate
        let explicit = GameSettings {
            virtual_desktop: Some(Resolution {
                width: 1280,
                height: 720,
            }),
            ..GameSettings::default()
        };
        assert_eq!(
            resolve_display_plan(&explicit, &make_caps(3024, 1964, 120_000)),
            DisplayPlan {
                virtual_width: 1280,
                virtual_height: 720,
                max_refresh_mhz: 120_000,
            }
        );
    }

    #[test]
    fn generates_font_registry_for_all_locales_and_smoothing() {
        let facts = base_facts(
            EngineKind::Kirikiri,
            ExecutableArch::X86,
            GraphicsPath::CncDdraw,
        );
        for (locale, expected_lc, expected_ui_family) in [
            (
                TextLocale::JapaneseShiftJis,
                "ja_JP.UTF-8",
                "Noto Sans CJK JP",
            ),
            (
                TextLocale::SimplifiedChineseGbk,
                "zh_CN.UTF-8",
                "Noto Sans CJK SC",
            ),
            (
                TextLocale::TraditionalChineseBig5,
                "zh_TW.UTF-8",
                "Noto Sans CJK TC",
            ),
            (TextLocale::Utf8, "en_US.UTF-8", "Noto Sans CJK SC"),
        ] {
            let mut font_map = BTreeMap::new();
            font_map.insert("MS Gothic".to_string(), "Custom Gothic".to_string());
            let settings = GameSettings {
                text_locale: Some(locale),
                font_map,
                font_smoothing: FontSmoothing::On,
                audio_driver: AudioDriver::Disabled,
                ..GameSettings::default()
            };
            let p = plan(&facts, &settings, &android_caps()).unwrap();
            assert_eq!(p.env.get("LC_ALL").map(String::as_str), Some(expected_lc));
            assert_eq!(p.env.get("LANG").map(String::as_str), Some(expected_lc));

            // 验证 MS Shell Dlg 使用对应区域的 UI 族名
            let ui_sub = p
                .registry
                .iter()
                .find(|r| r.path.ends_with("FontSubstitutes") && r.name == "MS Shell Dlg")
                .expect("MS Shell Dlg substitute");
            assert_eq!(ui_sub.value, RegistryValue::String(expected_ui_family.to_string()));

            // 验证用户 font_map 生效
            let ms_gothic = p
                .registry
                .iter()
                .find(|r| r.path.ends_with("FontSubstitutes") && r.name == "MS Gothic")
                .expect("MS Gothic substitute");
            assert_eq!(ms_gothic.value, RegistryValue::String("Custom Gothic".to_string()));

            // 验证 FontLink\SystemLink 为 MultiSz
            let link = p
                .registry
                .iter()
                .find(|r| r.path.ends_with("SystemLink") && r.name == "Roboto")
                .expect("Roboto system link");
            assert!(matches!(link.value, RegistryValue::MultiSz(ref v) if !v.is_empty()));

            // 验证字形平滑与音频禁用注册表项
            assert!(p.registry.iter().any(|r| {
                r.path.ends_with("Desktop")
                    && r.name == "FontSmoothingType"
                    && r.value == RegistryValue::Dword(2)
            }));
            assert!(p.registry.iter().any(|r| {
                r.path.ends_with("Drivers")
                    && r.name == "Audio"
                    && r.value == RegistryValue::String(String::new())
            }));
            assert!(p.registry.iter().any(|r| {
                r.path.ends_with("Drivers")
                    && r.name == "Graphics"
                    && r.value == RegistryValue::String("android".to_string())
            }));
            assert!(
                p.font_stamp_key.starts_with("v7|"),
                "expected bumped font_stamp_key version, got {}",
                p.font_stamp_key
            );
        }
    }

    #[test]
    fn emits_font_assoc_and_timezone_registry_even_without_system_cjk_fonts() {
        let facts = base_facts(
            EngineKind::Kirikiri,
            ExecutableArch::X86,
            GraphicsPath::CncDdraw,
        );
        let mut caps_no_fonts = android_caps();
        caps_no_fonts.system_fonts.clear();

        let assoc_path =
            r"HKEY_LOCAL_MACHINE\System\CurrentControlSet\Control\FontAssoc\Associated Charset";
        let tz_path = r"HKEY_LOCAL_MACHINE\System\CurrentControlSet\Control\TimeZoneInformation";

        for (locale, expected_assoc, expected_tz) in [
            (
                TextLocale::JapaneseShiftJis,
                Some(("NO", "NO", "NO")),
                Some(("Tokyo Standard Time", (-540i32) as u32)),
            ),
            (
                TextLocale::SimplifiedChineseGbk,
                Some(("YES", "YES", "NO")),
                Some(("China Standard Time", (-480i32) as u32)),
            ),
            (
                TextLocale::TraditionalChineseBig5,
                Some(("YES", "YES", "NO")),
                Some(("Taipei Standard Time", (-480i32) as u32)),
            ),
            (TextLocale::Utf8, Some(("NO", "NO", "NO")), None),
        ] {
            let settings = GameSettings {
                text_locale: Some(locale),
                ..GameSettings::default()
            };
            let p = plan(&facts, &settings, &caps_no_fonts).unwrap();

            let assoc_entries: Vec<&RegistryEntry> =
                p.registry.iter().filter(|r| r.path == assoc_path).collect();
            match expected_assoc {
                Some((ansi, oem, symbol)) => {
                    assert_eq!(assoc_entries.len(), 3, "locale={locale:?}");
                    for (name, expected_val) in [
                        ("ANSI(00)", ansi),
                        ("OEM(FF)", oem),
                        ("SYMBOL(02)", symbol),
                    ] {
                        assert!(
                            assoc_entries.iter().any(|r| {
                                r.name == name
                                    && r.value == RegistryValue::String(expected_val.to_string())
                            }),
                            "missing {name}={expected_val} for {locale:?}"
                        );
                    }
                }
                None => assert!(
                    assoc_entries.is_empty(),
                    "Utf8 should not emit FontAssoc entries"
                ),
            }

            let tz_entries: Vec<&RegistryEntry> =
                p.registry.iter().filter(|r| r.path == tz_path).collect();
            match expected_tz {
                Some((tz_name, bias)) => {
                    assert_eq!(tz_entries.len(), 7, "locale={locale:?}");
                    for name in ["TimeZoneKeyName", "StandardName", "DaylightName"] {
                        assert!(
                            tz_entries.iter().any(|r| {
                                r.name == name
                                    && r.value == RegistryValue::String(tz_name.to_string())
                            }),
                            "missing {name}={tz_name} for {locale:?}"
                        );
                    }
                    for (name, val) in [
                        ("Bias", bias),
                        ("StandardBias", 0),
                        ("DaylightBias", 0),
                        ("ActiveTimeBias", bias),
                    ] {
                        assert!(
                            tz_entries
                                .iter()
                                .any(|r| r.name == name && r.value == RegistryValue::Dword(val)),
                            "missing {name}={val} for {locale:?}"
                        );
                    }
                }
                None => assert!(
                    tz_entries.is_empty(),
                    "Utf8 should not override TimeZoneInformation"
                ),
            }
        }
    }

    #[test]
    fn plans_locale_keyboard_geo_and_validates_windows_versions() {
        let facts = base_facts(
            EngineKind::GenericWindows,
            ExecutableArch::X86,
            GraphicsPath::DxvkVulkan,
        );
        let caps = android_caps();
        for (locale, lcid, name, nation) in [
            (TextLocale::JapaneseShiftJis, "00000411", "ja-JP", "122"),
            (TextLocale::SimplifiedChineseGbk, "00000804", "zh-CN", "45"),
            (
                TextLocale::TraditionalChineseBig5,
                "00000404",
                "zh-TW",
                "237",
            ),
        ] {
            let settings = GameSettings {
                text_locale: Some(locale),
                windows_version: Some("win7".into()),
                ..Default::default()
            };
            let p = plan(&facts, &settings, &caps).unwrap();
            for (path, key, value) in [
                (r"Control Panel\International", "Locale", lcid),
                (r"Control Panel\International", "LocaleName", name),
                (r"International\Geo", "Nation", nation),
                (r"Keyboard Layout\Preload", "1", lcid),
                (r"Software\Wine", "Version", "win7"),
            ] {
                assert!(p.registry.iter().any(|e| e.path.ends_with(path)
                    && e.name == key
                    && e.value == RegistryValue::String(value.into())));
            }
            for version in locale::WINDOWS_VERSIONS {
                let updated = apply_overrides(
                    p.clone(),
                    &LaunchOverrides {
                        windows_version: Some((*version).into()),
                        ..Default::default()
                    },
                )
                .unwrap();
                let entry = updated
                    .registry
                    .iter()
                    .find(|e| e.path == locale::WINE_KEY && e.name == "Version");
                if *version == "auto" {
                    assert_eq!(
                        serde_json::to_value(&entry.unwrap().value).unwrap(),
                        serde_json::json!({"type": "delete"})
                    );
                } else {
                    assert_eq!(
                        entry.unwrap().value,
                        RegistryValue::String((*version).into())
                    );
                }
                assert_eq!(
                    p.font_stamp_key == updated.font_stamp_key,
                    *version == "win7"
                );
            }
            assert!(
                apply_overrides(
                    p,
                    &LaunchOverrides {
                        windows_version: Some("win2".into()),
                        ..Default::default()
                    }
                )
                .is_err()
            );
        }
        assert!(
            plan(
                &facts,
                &GameSettings {
                    windows_version: Some("win2".into()),
                    ..Default::default()
                },
                &caps
            )
            .is_err()
        );
    }

    #[test]
    fn registers_bundled_fonts_mono_aliases_and_substitution_targets() {
        let mut facts = base_facts(
            EngineKind::GenericWindows,
            ExecutableArch::X86,
            GraphicsPath::DxvkVulkan,
        );
        facts.bundled_fonts = vec!["fonts/Novel.ttf".into()];
        let mut caps = android_caps();
        caps.system_fonts.push(SystemFontInfo {
            path: "/system/fonts/mono.ttc".into(),
            file_name: "mono.ttc".into(),
            families: vec![
                "Noto Sans Mono CJK JP".into(),
                "Noto Sans Mono CJK SC".into(),
                "Noto Sans Mono CJK TC".into(),
            ],
            is_latin_fallback: false,
        });
        let p = plan(&facts, &Default::default(), &caps).unwrap();
        assert!(
            p.registry
                .iter()
                .any(|e| e.path.ends_with(r"CurrentVersion\Fonts")
                    && e.value == RegistryValue::String("umeshu_game_0_Novel.ttf".into()))
        );
        for alias in [
            "SimSun",
            "NSimSun",
            "MS Gothic",
            "MS Mincho",
            "MingLiU",
            "宋体",
            "新宋体",
            "細明體",
            "ＭＳ 明朝",
            "ＭＳ ゴシック",
            "新細明體",
            "Courier New",
            "Times New Roman",
            "Verdana",
            "Gulim",
            "Batang",
        ] {
            let RegistryValue::String(target) = &p
                .registry
                .iter()
                .find(|e| e.path.ends_with("FontSubstitutes") && e.name == alias)
                .unwrap()
                .value
            else {
                panic!("missing substitution");
            };
            match alias {
                "宋体" | "新宋体" | "SimSun" | "NSimSun" => {
                    assert_eq!(target, "Noto Sans Mono CJK SC")
                }
                "ＭＳ 明朝" | "ＭＳ ゴシック" | "MS Gothic" | "MS Mincho" => {
                    assert_eq!(target, "Noto Sans Mono CJK JP")
                }
                "細明體" | "MingLiU" => assert_eq!(target, "Noto Sans Mono CJK TC"),
                "新細明體" => assert!(!target.contains("Mono")),
                _ => {}
            }
            assert!(
                p.registry
                    .iter()
                    .any(|e| e.path.ends_with("SystemLink") && &e.name == target)
            );
        }
        assert!(
            p.stage_files
                .iter()
                .any(|f| f.asset_id == "system_font:/system/fonts/mono.ttc")
        );
        facts.bundled_fonts.clear();
        assert_ne!(
            plan(&facts, &Default::default(), &caps)
                .unwrap()
                .font_stamp_key,
            p.font_stamp_key
        );
    }

    #[test]
    fn plans_batch_entry_optional_dxvk_modules_and_runtime_advice() {
        let mut facts = base_facts(
            EngineKind::GenericWindows,
            ExecutableArch::X86,
            GraphicsPath::DxvkVulkan,
        );
        facts.missing_runtime_dlls = [
            "mfc42u.dll",
            "mfc140.dll",
            "mscoree.dll",
            "msvcr110.dll",
            "msvcp110.dll",
            "msxml3.dll",
            "msxml6.dll",
            "wmp.dll",
        ]
        .map(String::from)
        .into();
        facts.disc_images = vec!["disc.cue".into(), "disc.ISO".into()];
        let mut caps = macos_caps();
        caps.available_components.dxvk_x86 = true;
        let settings = GameSettings {
            executable: Some("Start.Bat".into()),
            ..Default::default()
        };
        let p = plan(&facts, &settings, &caps).unwrap();
        assert_eq!(p.executable, "Start.Bat");
        assert_eq!(p.disc_image.as_deref(), Some("disc.ISO"));
        for dll in ["d3d8", "d3d10", "d3d10_1"] {
            assert!(p.env["WINEDLLOVERRIDES"].contains(&format!("{dll}=n,b")));
            assert!(
                p.stage_files
                    .iter()
                    .any(|s| s.asset_id == format!("dxvk/x32/{dll}.dll") && s.optional)
            );
        }
        for hint in [
            "MFC42",
            "MFC140",
            ".NET CLR",
            "Visual C++ 2012",
            "MSXML 3.0",
            "MSXML 6.0",
            "Windows Media Player",
        ] {
            assert!(p.warnings.iter().any(|w| w.contains(hint)));
        }
    }

    fn macos_caps() -> DeviceCaps {
        DeviceCaps {
            available_components: AvailableComponents {
                fex_wow64: true,
                fex_arm64ec: true,
                dxvk_x86: true,
                dxvk_x64: true,
                dxvk_arm64ec: true,
                moltenvk: true,
                display_vk_layer: true,
                ..Default::default()
            },
            ..DeviceCaps::default()
        }
    }

    #[test]
    fn dxmt_selection_respects_platform_arch_and_manual_backend() {
        let facts = base_facts(
            EngineKind::GenericWindows,
            ExecutableArch::X86,
            GraphicsPath::DxvkVulkan,
        );
        let mut caps = macos_caps();
        let s = GameSettings::default();
        let c = &mut caps.available_components;
        c.dxmt_x86 = true;
        c.dxmt_x64 = true;
        let p = plan(&facts, &s, &caps).unwrap();
        assert_eq!(p.graphics, GraphicsPath::DxmtMetal);
        assert_eq!(p.surface_backend, SurfaceBackendKind::Metal);
        assert!(!p.use_turnip);
        for key in [
            "UMESHU_MOLTENVK",
            "VK_INSTANCE_LAYERS",
            "UMESHU_DXMT_NATIVE",
            "DXVK_LOG_PATH",
        ] {
            assert!(!p.env.contains_key(key));
        }
        for variant in ["x32", "x64"] {
            for dll in [
                "dxgi",
                "d3d11",
                "d3d9",
                "winemetal",
                "d3d10core",
                "d3d10",
                "d3d10_1",
                "d3d8",
            ] {
                assert!(p.stage_files.iter().any(|f| f.asset_id
                    == format!("dxmt/{variant}/{dll}.dll")
                    && !f.optional));
            }
        }
        let explicit = GameSettings {
            graphics_override: GraphicsOverride::Dxvk,
            ..s.clone()
        };
        assert_eq!(
            plan(&facts, &explicit, &caps).unwrap().graphics,
            GraphicsPath::DxvkVulkan
        );
        caps.host_arch = HostArch::X86_64;
        assert_eq!(
            plan(&facts, &s, &caps).unwrap().graphics,
            GraphicsPath::DxvkVulkan
        );
        let explicit = GameSettings {
            graphics_override: GraphicsOverride::Dxmt,
            ..s
        };
        let p = plan(&facts, &explicit, &android_caps()).unwrap();
        assert_eq!(p.graphics, GraphicsPath::DxvkVulkan);
        assert!(
            p.warnings
                .iter()
                .any(|w| w.contains("DXMT") && w.contains("Android"))
        );
        assert!(
            !p.stage_files
                .iter()
                .any(|f| f.asset_id.starts_with("dxmt/"))
        );
    }

    #[test]
    fn dxmt_requires_matching_arch_and_all_native_proxies() {
        let mut facts = base_facts(
            EngineKind::GenericWindows,
            ExecutableArch::X86,
            GraphicsPath::DxvkVulkan,
        );
        let mut caps = macos_caps();
        let explicit = GameSettings { graphics_override: GraphicsOverride::Dxmt, ..Default::default() };
        caps.available_components.dxmt_x86_native = true;
        for d3d8 in [false, true] {
            caps.available_components.dxmt_x86_native_d3d8 = Some(d3d8);
            caps.available_components.dxmt_x86_native_d3d9 = Some(!d3d8);
            let p = plan(&facts, &GameSettings::default(), &caps).unwrap();
            assert_eq!(p.graphics, GraphicsPath::DxvkVulkan);
            assert!(matches!(plan(&facts, &explicit, &caps), Err(LaunchError::DxmtUnavailable(ExecutableArch::X86))));
        }
        caps.available_components.dxmt_x86_native_d3d9 = Some(true);
        let p = plan(&facts, &GameSettings::default(), &caps).unwrap();
        assert_eq!(p.graphics, GraphicsPath::DxmtMetal);
        assert_eq!(p.env["UMESHU_DXMT_NATIVE_BACKEND"], "dxmt");
        assert!(p.env["WINEDLLOVERRIDES"].split(';').any(|d| d == "d3d9=n"));
        facts.arch = ExecutableArch::X64;
        let p = plan(&facts, &GameSettings::default(), &caps).unwrap();
        assert_eq!(p.graphics, GraphicsPath::DxvkVulkan);
        assert!(matches!(plan(&facts, &explicit, &caps), Err(LaunchError::DxmtUnavailable(ExecutableArch::X64))));
        caps.available_components.dxmt_x64 = true;
        let p = plan(&facts, &GameSettings::default(), &caps).unwrap();
        assert_eq!(p.graphics, GraphicsPath::DxmtMetal);
        for dir in ["x32-native", "x64"] {
            assert!(p.stage_files.iter().any(|f| f.asset_id == format!("dxmt/{dir}/d3d9.dll") && !f.optional));
        }
        caps.available_components.dxmt_x86_native = false;
        facts.arch = ExecutableArch::X86;
        assert_eq!(plan(&facts, &GameSettings::default(), &caps).unwrap().graphics, GraphicsPath::DxvkVulkan);
    }

    #[test]
    fn dxmt_overrides_and_validation_cover_settings_and_existing_plans() {
        let facts = base_facts(
            EngineKind::GenericWindows,
            ExecutableArch::X86,
            GraphicsPath::CncDdraw,
        );
        let mut caps = macos_caps();
        caps.available_components.dxmt_x86 = true;
        let mut settings = GameSettings {
            graphics_override: GraphicsOverride::Dxmt,
            dxmt_conf_overrides: BTreeMap::from([(
                "dxmt.metalSpatialUpscaleFactor".into(),
                "1.5".into(),
            )]),
            ..Default::default()
        };
        let mut overrides: LaunchOverrides = serde_json::from_str(
            r#"{"frame_rate_cap":45,"dxmt_conf_overrides":{"d3d9.maxFrameRate":"30","dxmt.test":"yes"}}"#
        ).unwrap();
        let base = plan(&facts, &settings, &caps).unwrap();
        for mut p in [
            plan_with_overrides(&facts, &settings, Some(&overrides), &caps).unwrap(),
            apply_overrides(base.clone(), &overrides).unwrap(),
        ] {
            let conf = &p
                .write_files
                .iter()
                .find(|f| f.target_in_prefix == "dxmt.conf")
                .unwrap()
                .contents;
            for line in [
                "d3d11.preferredMaxFrameRate = 45",
                "d3d9.maxFrameRate = 30",
                "dxmt.metalSpatialUpscaleFactor = 1.5",
                "dxmt.test = yes",
            ] {
                assert!(conf.lines().any(|l| l == line));
            }
            assert_eq!(conf.matches("d3d9.maxFrameRate").count(), 1);
            p.surface_backend = SurfaceBackendKind::Vulkan;
            assert!(validate_plan(&p).is_err());
        }
        let select: LaunchOverrides =
            serde_json::from_str(r#"{"graphics_override":"dxmt"}"#).unwrap();
        let selected =
            plan_with_overrides(&facts, &GameSettings::default(), Some(&select), &caps).unwrap();
        assert_eq!(selected.graphics, GraphicsPath::DxmtMetal);
        assert!(apply_overrides(base.clone(), &select).is_err());
        settings
            .dxmt_conf_overrides
            .insert("bad=key".into(), "0".into());
        assert!(plan(&facts, &settings, &caps).is_err());
        overrides
            .dxmt_conf_overrides
            .insert("bad".into(), "1\nother = 2".into());
        assert!(apply_overrides(base, &overrides).is_err());
    }

    #[test]
    fn dxmt_host_present_enables_live_fps_and_avoids_d3d11_double_cap() {
        let facts = base_facts(
            EngineKind::GenericWindows,
            ExecutableArch::X86,
            GraphicsPath::DxvkVulkan,
        );
        let mut caps = macos_caps();
        caps.available_components.dxmt_x86_native = true;
        caps.available_components.dxmt_x86_native_d3d8 = Some(true);
        caps.available_components.dxmt_x86_native_d3d9 = Some(true);

        // Host presentation: MacosFrameSender consumes UMESHU_TARGET_FPS_FILE,
        // and dxmt.conf leaves d3d11.preferredMaxFrameRate = 0 so live FPS can be raised.
        let mut host_settings = GameSettings {
            frame_rate_cap: Some(30),
            ..Default::default()
        };
        host_settings
            .env_overrides
            .insert("UMESHU_MACOS_PRESENT".into(), "host".into());
        host_settings
            .env_overrides
            .insert("UMESHU_HOST_SOCKET".into(), "/tmp/umeshu-host.sock".into());
        let host_base = plan(&facts, &host_settings, &caps).unwrap();
        assert_eq!(host_base.graphics, GraphicsPath::DxmtMetal);
        assert!(host_base.live_controls.supports_live_fps);
        assert_eq!(
            host_base.live_controls.target_fps_file.as_deref(),
            Some("umeshu-target-fps")
        );
        assert_eq!(host_base.live_controls.initial_target_fps, Some(30));
        assert_eq!(
            host_base.prefix_env_paths.get("UMESHU_TARGET_FPS_FILE").map(String::as_str),
            Some("umeshu-target-fps")
        );
        assert_eq!(
            host_base.env.get("UMESHU_TARGET_FPS").map(String::as_str),
            Some("30")
        );
        let fps_file = host_base
            .write_files
            .iter()
            .find(|f| f.target_in_prefix == "umeshu-target-fps")
            .expect("umeshu-target-fps emitted for host DXMT");
        assert_eq!(fps_file.contents, "30\n");
        let conf = &host_base
            .write_files
            .iter()
            .find(|f| f.target_in_prefix == "dxmt.conf")
            .unwrap()
            .contents;
        assert!(conf.starts_with("# umeshu-managed-v1\n"));
        assert!(conf.lines().any(|l| l == "d3d11.preferredMaxFrameRate = 0"));
        assert!(!conf.lines().any(|l| l.starts_with("d3d9.maxFrameRate")));

        // Updating frame_rate_cap via overrides updates live controls without
        // writing a static D3D11 cap into dxmt.conf, while explicit dxmt_conf_overrides still apply.
        let overrides: LaunchOverrides = serde_json::from_str(
            r#"{"frame_rate_cap":45,"dxmt_conf_overrides":{"dxmt.test":"yes"}}"#,
        )
        .unwrap();
        for p in [
            plan_with_overrides(&facts, &host_settings, Some(&overrides), &caps).unwrap(),
            apply_overrides(host_base.clone(), &overrides).unwrap(),
        ] {
            assert!(p.live_controls.supports_live_fps);
            assert_eq!(p.live_controls.initial_target_fps, Some(45));
            assert_eq!(p.env.get("UMESHU_TARGET_FPS").map(String::as_str), Some("45"));
            let fps_file = p
                .write_files
                .iter()
                .find(|f| f.target_in_prefix == "umeshu-target-fps")
                .unwrap();
            assert_eq!(fps_file.contents, "45\n");
            let conf = &p
                .write_files
                .iter()
                .find(|f| f.target_in_prefix == "dxmt.conf")
                .unwrap()
                .contents;
            assert!(conf.lines().any(|l| l == "d3d11.preferredMaxFrameRate = 0"));
            assert!(conf.lines().any(|l| l == "dxmt.test = yes"));
            assert!(!conf.lines().any(|l| l.starts_with("d3d9.maxFrameRate")));
        }

        // Explicit d3d11.preferredMaxFrameRate override still wins in host mode.
        let explicit_d3d11: LaunchOverrides = serde_json::from_str(
            r#"{"frame_rate_cap":0,"dxmt_conf_overrides":{"d3d11.preferredMaxFrameRate":"50"}}"#,
        )
        .unwrap();
        for p in [
            plan_with_overrides(&facts, &host_settings, Some(&explicit_d3d11), &caps).unwrap(),
            apply_overrides(host_base, &explicit_d3d11).unwrap(),
        ] {
            assert_eq!(p.live_controls.initial_target_fps, Some(0));
            assert_eq!(p.env.get("UMESHU_TARGET_FPS").map(String::as_str), Some("0"));
            let conf = &p
                .write_files
                .iter()
                .find(|f| f.target_in_prefix == "dxmt.conf")
                .unwrap()
                .contents;
            assert!(conf.lines().any(|l| l == "d3d11.preferredMaxFrameRate = 50"));
        }

        // Traditional Wine window mode (UMESHU_MACOS_PRESENT=wine, unset, or empty host socket)
        // has no MacosFrameSender consumer: keep live_controls off and retain static dxmt.conf.
        for env_overrides in [
            BTreeMap::new(),
            BTreeMap::from([("UMESHU_MACOS_PRESENT".into(), "wine".into())]),
            BTreeMap::from([("UMESHU_MACOS_PRESENT".into(), "host".into())]),
            BTreeMap::from([
                ("UMESHU_MACOS_PRESENT".into(), "host".into()),
                ("UMESHU_HOST_SOCKET".into(), "".into()),
            ]),
        ] {
            let wine_settings = GameSettings {
                frame_rate_cap: Some(45),
                env_overrides,
                ..Default::default()
            };
            let wine_plan = plan(&facts, &wine_settings, &caps).unwrap();
            assert_eq!(wine_plan.graphics, GraphicsPath::DxmtMetal);
            assert!(!wine_plan.live_controls.supports_live_fps);
            assert!(wine_plan.live_controls.target_fps_file.is_none());
            assert!(!wine_plan.env.contains_key("UMESHU_TARGET_FPS"));
            assert!(!wine_plan.prefix_env_paths.contains_key("UMESHU_TARGET_FPS_FILE"));
            assert!(
                !wine_plan
                    .write_files
                    .iter()
                    .any(|f| f.target_in_prefix == "umeshu-target-fps")
            );
            let conf = &wine_plan
                .write_files
                .iter()
                .find(|f| f.target_in_prefix == "dxmt.conf")
                .unwrap()
                .contents;
            assert!(conf.lines().any(|l| l == "d3d11.preferredMaxFrameRate = 45"));
            assert!(conf.lines().any(|l| l == "d3d9.maxFrameRate = 45"));
        }
    }

    #[test]
    fn macos_arm64_stages_both_fex_translators_for_each_guest() {
        let mut caps = macos_caps();
        assert_eq!(caps.platform, Platform::Macos);
        assert_eq!(caps.host_arch, HostArch::Aarch64);
        assert_eq!(caps.page_size, 16384);
        for arch in [ExecutableArch::X86, ExecutableArch::X64] {
            let facts = base_facts(EngineKind::Artemis, arch, GraphicsPath::GdiDirtySurface);
            let p = plan(&facts, &GameSettings::default(), &caps).unwrap();
            for (source, target, guest) in [
                ("libwow64fex.dll", "xtajit.dll", ExecutableArch::X86),
                ("libarm64ecfex.dll", "xtajit64.dll", ExecutableArch::X64),
            ] {
                assert!(p.stage_files.iter().any(|file| {
                    file.asset_id == format!("fex/{source}")
                        && file.target_in_prefix == format!("drive_c/windows/system32/{target}")
                        && file.mode == StageMode::Copy
                        && file.optional == (guest != arch)
                }));
            }
            assert_eq!(p.env["FEX_TSOENABLED"], "1");
            assert_eq!(p.env["FEX_HALFBARRIERTSOENABLED"], "1");
            assert_eq!(p.env["FEX_VECTORTSOENABLED"], "0");
            assert_eq!(p.env["FEX_MEMCPYSETTSOENABLED"], "0");
            assert_eq!(p.env["FEX_MULTIBLOCK"], "1");
            assert_eq!(
                p.env.get("FEX_X87REDUCEDPRECISION").map(String::as_str),
                (arch == ExecutableArch::X86).then_some("1")
            );
            assert!(!p.env.contains_key("UMESHU_MOLTENVK"));
            assert!(!p.env.contains_key("VK_INSTANCE_LAYERS"));
            assert!(!p.registry.iter().any(|r| r.name == "Graphics"));
        }
        let facts = base_facts(
            EngineKind::Artemis,
            ExecutableArch::X86,
            GraphicsPath::GdiDirtySurface,
        );
        let settings = GameSettings {
            fex_tso: TriState::Off,
            fex_x87_reduced_precision: TriState::Off,
            ..Default::default()
        };
        let p = plan(&facts, &settings, &caps).unwrap();
        assert_eq!(p.env["FEX_TSOENABLED"], "0");
        assert_eq!(p.env["FEX_X87REDUCEDPRECISION"], "0");
        assert!(!p.env.contains_key("FEX_HALFBARRIERTSOENABLED"));
        caps.host_arch = HostArch::X86_64;
        let p = plan(&facts, &settings, &caps).unwrap();
        assert!(!p.env.keys().any(|key| key.starts_with("FEX_")));
        assert!(!p.stage_files.iter().any(|s| s.asset_id.starts_with("fex/")));
    }

    #[test]
    fn macos_host_preserves_late_vulkan_and_opengl_presenters() {
        let mut facts = base_facts(
            EngineKind::GenericWindows,
            ExecutableArch::X86,
            GraphicsPath::GdiDirtySurface,
        );
        let mut settings = GameSettings::default();
        settings.env_overrides.insert("UMESHU_MACOS_PRESENT".into(), "host".into());
        let caps = macos_caps();
        let p = plan(&facts, &settings, &caps).unwrap();
        assert_eq!(p.surface_backend, SurfaceBackendKind::Cpu);
        assert_eq!(p.env["VK_INSTANCE_LAYERS"], "VK_LAYER_UMESHU_display");
        facts.bundled_configs.ddraw_ini_content = Some("[ddraw]\nrenderer = OpenGL ; comment".into());
        for graphics in [GraphicsPath::CncDdraw, GraphicsPath::OpenGlVulkan] {
            facts.recommended_graphics = graphics;
            let p = plan(&facts, &settings, &caps).unwrap();
            assert_eq!(p.env["UMESHU_MACOS_PRESENT"], "host");
            assert_eq!(p.env["VK_INSTANCE_LAYERS"], "VK_LAYER_UMESHU_display");
            assert!(!p.warnings.iter().any(|s| s.contains("Wine presentation")));
        }
    }

    #[test]
    fn macos_arm64_prefers_arm64ec_dxvk_and_enables_bundled_vulkan() {
        let facts = base_facts(
            EngineKind::UnityIl2Cpp,
            ExecutableArch::X64,
            GraphicsPath::DxvkVulkan,
        );
        let mut caps = macos_caps();
        let settings = GameSettings {
            upscaler: UpscalerMode::Anime4kFast,
            frame_rate_cap: Some(45),
            ..Default::default()
        };
        let p = plan(&facts, &settings, &caps).unwrap();
        assert!(!p.use_turnip);
        assert!(!p.env.contains_key("TU_DEBUG"));
        assert_eq!(p.env["UMESHU_MOLTENVK"], "1");
        assert_eq!(p.env["VK_INSTANCE_LAYERS"], "VK_LAYER_UMESHU_display");
        assert_eq!(p.env["UMESHU_DISPLAY_UPSCALER"], "anime4k_fast");
        assert_eq!(p.env["UMESHU_DISPLAY_DEDUP"], "1");
        assert!(p.stage_files.iter().any(|s| {
            s.asset_id == "dxvk/arm64ec/d3d11.dll"
                && s.target_in_prefix == "drive_c/windows/system32/d3d11.dll"
        }));
        assert!(
            !p.stage_files
                .iter()
                .any(|s| s.asset_id.starts_with("dxvk/x64/"))
        );
        assert!(p.env["WINEDLLOVERRIDES"].contains("d3d11=n,b"));
        let overrides = LaunchOverrides {
            upscaler: Some(UpscalerMode::Off),
            ..Default::default()
        };
        let p = apply_overrides(p, &overrides).unwrap();
        assert_eq!(p.env["UMESHU_DISPLAY_UPSCALER"], "off");

        caps.available_components.dxvk_arm64ec = false;
        caps.available_components.moltenvk = false;
        caps.available_components.display_vk_layer = false;
        let p = plan(&facts, &settings, &caps).unwrap();
        assert!(
            p.stage_files
                .iter()
                .any(|s| s.asset_id == "dxvk/x64/d3d11.dll")
        );
        assert!(
            p.warnings
                .iter()
                .any(|w| w.contains("MoltenVK is not staged"))
        );
        assert!(!p.env.contains_key("UMESHU_MOLTENVK"));
        assert!(!p.env.contains_key("VK_INSTANCE_LAYERS"));
        assert!(!p.env.contains_key("UMESHU_DISPLAY_UPSCALER"));
        assert!(!p.env.contains_key("UMESHU_DISPLAY_DEDUP"));
    }

    #[test]
    fn macos_dxvk_uses_effective_cap_and_respects_per_api_overrides() {
        let facts = base_facts(
            EngineKind::GenericWindows,
            ExecutableArch::X86,
            GraphicsPath::DxvkVulkan,
        );
        for (cap, expected) in [(None, 60), (Some(0), 0), (Some(45), 45), (Some(150), 120)] {
            let settings = GameSettings {
                frame_rate_cap: cap,
                dxvk_conf_overrides: BTreeMap::from([("dxgi.maxFrameRate".into(), "30".into())]),
                ..Default::default()
            };
            let p = plan(&facts, &settings, &macos_caps()).unwrap();
            let conf = p
                .write_files
                .iter()
                .find(|w| w.target_in_prefix == "dxvk.conf")
                .unwrap();
            assert!(
                conf.contents
                    .contains(&format!("d3d9.maxFrameRate = {expected}\n"))
            );
            assert!(conf.contents.contains("dxgi.maxFrameRate = 30\n"));
        }
    }

    #[test]
    fn arm64_android_uses_x86_native_dxvk_proxy_when_staged() {
        let facts = base_facts(
            EngineKind::GenericWindows,
            ExecutableArch::X86,
            GraphicsPath::DxvkVulkan,
        );
        let mut caps = android_caps();
        caps.available_components.dxvk_x86_native = true;

        let assert_native_plan = |p: &LaunchPlan| {
            assert_eq!(p.env.get("DXVK_WSI_DRIVER").map(String::as_str), Some("Umeshu"));
            for dll in ["dxgi.dll", "d3d11.dll"] {
                assert!(p.stage_files.iter().any(|s| {
                    s.asset_id == format!("dxvk/x32-native/{dll}")
                        && s.target_in_prefix == format!("drive_c/windows/syswow64/{dll}")
                        && !s.optional
                }));
                assert!(p.stage_files.iter().any(|s| {
                    s.asset_id == format!("dxvk/x32-native/{dll}")
                        && s.target_in_prefix == format!("umeshu-overrides/{dll}")
                        && !s.optional
                }));
            }
            for dll in ["d3d10core.dll", "d3d10.dll", "d3d10_1.dll", "d3d9.dll", "d3d8.dll"] {
                assert!(p.stage_files.iter().any(|s| {
                    s.asset_id == format!("dxvk/x32-native/{dll}")
                        && s.target_in_prefix == format!("drive_c/windows/syswow64/{dll}")
                        && s.optional
                }));
                assert!(p.stage_files.iter().any(|s| {
                    s.asset_id == format!("dxvk/x32-native/{dll}")
                        && s.target_in_prefix == format!("umeshu-overrides/{dll}")
                        && s.optional
                }));
            }
            assert!(!p.stage_files.iter().any(|s| s.asset_id.starts_with("dxvk/x32/")));

            let overrides = p.env.get("WINEDLLOVERRIDES").unwrap();
            for dll in ["d3d11", "dxgi"] {
                assert!(
                    overrides.split(';').any(|entry| entry == format!("{dll}=n")),
                    "expected {dll}=n in WINEDLLOVERRIDES: {overrides}"
                );
            }
            for dll in ["d3d8", "d3d9", "d3d10core", "d3d10", "d3d10_1"] {
                assert!(
                    overrides.split(';').any(|entry| entry == format!("{dll}=n,b")),
                    "missing Wine fallback for optional {dll}: {overrides}"
                );
            }
        };

        let p = plan(&facts, &GameSettings::default(), &caps).unwrap();
        assert_native_plan(&p);
        for available in [false, true] {
            caps.available_components.dxvk_x86_native_d3d8 = Some(available);
            caps.available_components.dxvk_x86_native_d3d9 = Some(!available);
            let p = plan(&facts, &GameSettings::default(), &caps).unwrap();
            for (dll, ready) in [("d3d8", available), ("d3d9", !available)] {
                assert_eq!(
                    p.stage_files
                        .iter()
                        .any(|s| s.asset_id == format!("dxvk/x32-native/{dll}.dll")),
                    ready
                );
                let mode = if ready { "n,b" } else { "b" };
                assert!(
                    p.env["WINEDLLOVERRIDES"]
                        .split(';')
                        .any(|e| e == format!("{dll}={mode}"))
                );
            }
        }

        let mut mac_caps = macos_caps();
        mac_caps.available_components.dxvk_x86_native = true;
        let mp = plan(&facts, &GameSettings::default(), &mac_caps).unwrap();
        assert!(!mp.env.contains_key("DXVK_WSI_DRIVER"));
        assert!(mp.stage_files.iter().any(|s| s.asset_id == "dxvk/x32/d3d11.dll"));
        assert!(
            mp.env
                .get("WINEDLLOVERRIDES")
                .is_some_and(|v| v.contains("d3d11=n,b"))
        );
    }

    #[test]
    fn selects_custom_executable_arch_and_respects_user_disabled_override() {
        let facts = base_facts(
            EngineKind::GenericWindows,
            ExecutableArch::X86,
            GraphicsPath::CncDdraw,
        );
        let mut dll_overrides = BTreeMap::new();
        dll_overrides.insert("mscoree".to_string(), "n,b".to_string());
        let settings = GameSettings {
            executable: Some("bin/alt64.exe".to_string()),
            graphics_override: GraphicsOverride::Dxvk,
            dll_overrides,
            ..GameSettings::default()
        };
        let p = plan(&facts, &settings, &android_caps()).unwrap();
        assert_eq!(p.executable, "bin/alt64.exe");
        assert_eq!(p.arch, ExecutableArch::X64);
        assert_eq!(p.graphics, GraphicsPath::DxvkVulkan);
        let overrides = p.env.get("WINEDLLOVERRIDES").unwrap();
        assert!(overrides.contains("mscoree=n,b"));
        assert!(overrides.ends_with("mshtml,winemenubuilder.exe=d"));
    }

    #[test]
    fn validate_plan_rejects_traversal_bad_overrides_zero_resolution_and_nul() {
        let facts = base_facts(
            EngineKind::Kirikiri,
            ExecutableArch::X86,
            GraphicsPath::CncDdraw,
        );
        let valid = plan(&facts, &GameSettings::default(), &android_caps()).unwrap();

        // 1. 路径穿越
        let mut bad_exe = valid.clone();
        bad_exe.executable = "../escape.exe".to_string();
        assert!(matches!(
            validate_plan(&bad_exe),
            Err(LaunchError::InvalidPath { .. })
        ));

        let mut abs_stage = valid.clone();
        abs_stage.stage_files.push(StageFile {
            asset_id: "x".to_string(),
            target_in_prefix: "/etc/passwd".to_string(),
            mode: StageMode::Copy,
            optional: false,
        });
        assert!(matches!(
            validate_plan(&abs_stage),
            Err(LaunchError::InvalidPath { .. })
        ));

        let mut bad_prefix_env = valid.clone();
        bad_prefix_env
            .prefix_env_paths
            .insert("DXVK_CONFIG_FILE".to_string(), "../dxvk.conf".to_string());
        assert!(matches!(
            validate_plan(&bad_prefix_env),
            Err(LaunchError::InvalidPath { .. })
        ));

        // 2. 零分辨率
        let mut zero_res = valid.clone();
        zero_res.display.virtual_width = 0;
        assert!(matches!(
            validate_plan(&zero_res),
            Err(LaunchError::InvalidDisplaySize { .. })
        ));

        // 3. 非法 WINEDLLOVERRIDES
        let mut bad_dll = valid.clone();
        bad_dll
            .env
            .insert("WINEDLLOVERRIDES".to_string(), "ddraw=invalid_mode".to_string());
        assert!(matches!(
            validate_plan(&bad_dll),
            Err(LaunchError::InvalidDllOverrides(_))
        ));

        // 4. 空环境变量键与 NUL 字节
        let mut empty_key = valid.clone();
        empty_key.env.insert(String::new(), "val".to_string());
        assert!(matches!(
            validate_plan(&empty_key),
            Err(LaunchError::InvalidEnvEntry { .. })
        ));

        let mut nul_arg = valid.clone();
        nul_arg.args.push("bad\0arg".to_string());
        assert!(matches!(
            validate_plan(&nul_arg),
            Err(LaunchError::InvalidArgument(_))
        ));

        // 5. 未知 schema_version
        let mut bad_ver = valid;
        bad_ver.schema_version = 99;
        assert!(matches!(
            validate_plan(&bad_ver),
            Err(LaunchError::UnsupportedSchemaVersion { version: 99, .. })
        ));
    }

    #[test]
    fn settings_schema_matches_every_game_settings_field() {
        let schema = settings_schema();
        assert_eq!(schema.schema_version, PROFILE_SCHEMA_VERSION);

        let schema_keys: BTreeSet<String> = schema.fields.iter().map(|f| f.key.clone()).collect();
        assert_eq!(
            schema_keys.len(),
            schema.fields.len(),
            "duplicate keys in settings_schema()"
        );

        let serialized = serde_json::to_value(GameSettings::default()).unwrap();
        let settings_keys: BTreeSet<String> = serialized
            .as_object()
            .unwrap()
            .keys()
            .filter(|k| k.as_str() != "schema_version")
            .cloned()
            .collect();

        assert_eq!(schema_keys, settings_keys);

        // 验证默认值与 GameSettings::default() 一致
        let obj = serialized.as_object().unwrap();
        for field in &schema.fields {
            assert_eq!(
                &field.default_value,
                obj.get(&field.key).unwrap(),
                "default_value mismatch for {}",
                field.key
            );
        }

        // 确保整体可序列化为 JSON
        let json = serde_json::to_string(&schema).unwrap();
        assert!(json.contains("\"frame_rate_cap\""));
    }

    #[test]
    fn schema_scaling_options_work_in_settings_and_overrides() {
        let schema = settings_schema();
        let field = schema.fields.iter().find(|f| f.key == "scaling").unwrap();
        assert!(!field.requires_restart);
        assert_eq!(field.default_value, "fit");
        let modes: Vec<_> = field.options.iter().map(|o| o.value.as_str()).collect();
        assert_eq!(modes, ["fit", "integer", "stretch", "fill"]);

        let facts = base_facts(
            EngineKind::GenericWindows,
            ExecutableArch::X86,
            GraphicsPath::DxvkVulkan,
        );
        let caps = android_caps();
        let base = plan(&facts, &GameSettings::default(), &caps).unwrap();
        for mode in modes {
            let json = serde_json::json!({ "scaling": mode });
            let settings: GameSettings = serde_json::from_value(json.clone()).unwrap();
            let overrides: LaunchOverrides = serde_json::from_value(json).unwrap();
            let planned = plan(&facts, &settings, &caps).unwrap();
            let merged = apply_overrides(base.clone(), &overrides).unwrap();
            assert_eq!(planned.presentation.scaling, settings.scaling);
            assert_eq!(merged.presentation.scaling, settings.scaling);
            assert_eq!(
                serde_json::to_value(merged.presentation).unwrap()["scaling"],
                mode
            );
        }
    }

    #[test]
    fn schema_lists_live_upscaler_options() {
        let schema = settings_schema();
        let field = schema.fields.iter().find(|f| f.key == "upscaler").unwrap();
        assert!(!field.requires_restart);
        assert_eq!(field.default_value, "off");
        let options: Vec<_> = field
            .options
            .iter()
            .map(|o| (o.value.as_str(), o.label.as_str()))
            .collect();
        assert_eq!(
            options,
            [
                ("off", "Off"),
                ("fsr1", "FSR 1.0 (2x)"),
                ("anime4k_fast", "Anime4K Fast (2x)"),
            ]
        );
    }

    #[test]
    fn presentation_plan_propagates_upscaler() {
        let facts = base_facts(
            EngineKind::GenericWindows,
            ExecutableArch::X86,
            GraphicsPath::DxvkVulkan,
        );
        for upscaler in [UpscalerMode::Fsr1, UpscalerMode::Anime4kFast] {
            let settings = GameSettings {
                upscaler,
                ..Default::default()
            };
            let planned = plan(&facts, &settings, &android_caps()).unwrap();
            assert_eq!(planned.presentation.upscaler, upscaler);
        }
    }

    #[test]
    fn presentation_plan_propagates_touch_and_fast_forward_modes() {
        let facts = base_facts(
            EngineKind::Kirikiri,
            ExecutableArch::X86,
            GraphicsPath::CncDdraw,
        );
        let settings = GameSettings {
            touch_mode: TouchMode::Trackpad,
            fast_forward_mode: FastForwardMode::Toggle,
            ..GameSettings::default()
        };
        let planned = plan(&facts, &settings, &android_caps()).unwrap();
        assert_eq!(planned.presentation.touch_mode, TouchMode::Trackpad);
        assert_eq!(
            planned.presentation.fast_forward_mode,
            FastForwardMode::Toggle
        );

        // 旧版不含 fast_forward_mode 的 JSON 仍可向后兼容反序列化为默认 hold
        let legacy = serde_json::json!({
            "scaling": "fit",
            "upscaler": "off",
            "orientation": "auto",
            "touch_mode": "trackpad"
        });
        let decoded: PresentationPlan = serde_json::from_value(legacy).unwrap();
        assert_eq!(decoded.touch_mode, TouchMode::Trackpad);
        assert_eq!(decoded.fast_forward_mode, FastForwardMode::Hold);
    }

    #[test]
    fn opengl_vulkan_android_desktop_and_override_planning() {
        let facts = base_facts(
            EngineKind::GenericWindows,
            ExecutableArch::X64,
            GraphicsPath::OpenGlVulkan,
        );

        // Android with full OpenGL/Zink/Turnip stack.
        let p = plan(&facts, &GameSettings::default(), &android_caps()).unwrap();
        assert_eq!(p.graphics, GraphicsPath::OpenGlVulkan);
        assert_eq!(p.surface_backend, SurfaceBackendKind::Vulkan);
        assert!(p.use_turnip);
        assert_eq!(p.env.get("UMESHU_GL_NATIVE").map(String::as_str), Some("1"));
        assert_eq!(p.env.get("GALLIUM_DRIVER").map(String::as_str), Some("zink"));
        assert_eq!(
            p.env.get("MESA_LOADER_DRIVER_OVERRIDE").map(String::as_str),
            Some("zink")
        );
        assert_eq!(
            p.env.get("LIBGL_ALWAYS_SOFTWARE").map(String::as_str),
            Some("0")
        );
        assert!(!p.env.contains_key("mesa_glthread"));
        assert_eq!(
            p.env.get("TU_DEBUG").map(String::as_str),
            Some("sysmem,noubwc")
        );
        assert_eq!(p.env.get("ZINK_DEBUG").map(String::as_str), Some("norp"));
        assert_eq!(
            p.env.get("MESA_SHADER_CACHE_DISABLE").map(String::as_str),
            Some("false")
        );
        assert_eq!(
            p.env.get("MESA_DISK_CACHE_SINGLE_FILE").map(String::as_str),
            Some("true")
        );
        assert_eq!(
            p.prefix_env_paths
                .get("MESA_SHADER_CACHE_DIR")
                .map(String::as_str),
            Some("mesa-cache")
        );
        assert_eq!(
            p.prefix_env_paths
                .get("UMESHU_TARGET_FPS_FILE")
                .map(String::as_str),
            Some("umeshu-target-fps")
        );
        assert!(p.live_controls.supports_live_fps);
        assert_eq!(p.warnings, Vec::<String>::new());

        // Android missing opengl_native and mesa_zink emits warnings.
        let mut missing_caps = android_caps();
        missing_caps.available_components.opengl_native = false;
        missing_caps.available_components.mesa_zink = false;
        let p_missing = plan(&facts, &GameSettings::default(), &missing_caps).unwrap();
        assert!(
            p_missing
                .warnings
                .iter()
                .any(|w| w.contains("libumeshu_gl.so")),
            "expected opengl_native warning: {:?}",
            p_missing.warnings
        );
        assert!(
            p_missing
                .warnings
                .iter()
                .any(|w| w.contains("Mesa Zink")),
            "expected mesa_zink warning: {:?}",
            p_missing.warnings
        );

        // GraphicsOverride::OpenGl overrides recommendation.
        let dxvk_facts = base_facts(
            EngineKind::GenericWindows,
            ExecutableArch::X64,
            GraphicsPath::DxvkVulkan,
        );
        let override_settings = GameSettings {
            graphics_override: GraphicsOverride::OpenGl,
            ..GameSettings::default()
        };
        let p_over = plan(&dxvk_facts, &override_settings, &android_caps()).unwrap();
        assert_eq!(p_over.graphics, GraphicsPath::OpenGlVulkan);

        // Desktop macOS emits friendly Apple OpenGL limit warning.
        let p_mac = plan(&facts, &GameSettings::default(), &macos_caps()).unwrap();
        assert_eq!(p_mac.graphics, GraphicsPath::OpenGlVulkan);
        assert_eq!(p_mac.surface_backend, SurfaceBackendKind::Cpu);
        assert!(!p_mac.env.contains_key("UMESHU_MOLTENVK"));
        assert!(!p_mac.env.contains_key("VK_INSTANCE_LAYERS"));
        assert!(!p_mac.env.contains_key("UMESHU_DISPLAY_UPSCALER"));
        assert!(!p_mac.env.contains_key("UMESHU_DISPLAY_DEDUP"));
        assert!(!p_mac.env.contains_key("UMESHU_GL_NATIVE"));
        assert!(
            p_mac.warnings.iter().any(|w| w.contains("OpenGL 4.1")),
            "expected macOS OpenGL warning: {:?}",
            p_mac.warnings
        );

        let mut host_gl = GameSettings::default();
        host_gl
            .env_overrides
            .insert("UMESHU_MACOS_PRESENT".into(), "host".into());
        let auto = plan(&facts, &host_gl, &macos_caps()).unwrap();
        assert!(!auto.warnings.iter().any(|w| w.contains("Apple OpenGL")));
        host_gl
            .env_overrides
            .insert("UMESHU_MACOS_OPENGL".into(), "apple".into());
        let apple = plan(&facts, &host_gl, &macos_caps()).unwrap();
        assert!(apple.warnings.iter().any(|w| w.contains("OpenGL 4.1")));

        // Backwards-compatible AvailableComponents JSON without new fields.
        let legacy_caps: AvailableComponents =
            serde_json::from_str(r#"{"turnip":true}"#).unwrap();
        assert!(legacy_caps.turnip);
        assert!(!legacy_caps.opengl_native);
        assert!(!legacy_caps.mesa_zink);
        assert!(!legacy_caps.moltenvk);
        assert!(!legacy_caps.display_vk_layer);

        // Schema exposes opengl override option.
        let schema = settings_schema();
        let gfx_field = schema
            .fields
            .iter()
            .find(|f| f.key == "graphics_override")
            .unwrap();
        assert!(gfx_field.options.iter().any(|o| o.value == "opengl"));
    }

    #[test]
    fn resolve_turnip_auto_uses_probe_results_and_falls_back_on_mali() {
        let dxvk_facts = base_facts(
            EngineKind::UnityIl2Cpp,
            ExecutableArch::X64,
            GraphicsPath::DxvkVulkan,
        );
        let gl_facts = base_facts(
            EngineKind::GenericWindows,
            ExecutableArch::X64,
            GraphicsPath::OpenGlVulkan,
        );

        // 1. MediaTek / Mali device with bundled Turnip staged, but kgsl inaccessible
        //    and Turnip probe failed -> auto must select system Vulkan cleanly.
        let mut mali_caps = android_caps();
        mali_caps.soc_model = "MT6989".to_string();
        mali_caps.gpu = "Mali-G720-Immortalis MC12".to_string();
        mali_caps.kgsl_accessible = false;
        mali_caps.turnip_vulkan = None;
        mali_caps.system_vulkan = Some(VulkanCaps {
            device_name: "Mali-G720-Immortalis MC12".to_string(),
            api_version: 0x0040_3000,
            driver_version: 1,
            shader_int64: true,
            external_memory_ahb: true,
        });

        let mali_dxvk = plan(&dxvk_facts, &GameSettings::default(), &mali_caps).unwrap();
        assert!(!mali_dxvk.use_turnip);
        assert!(!mali_dxvk.env.contains_key("TU_DEBUG"));
        assert!(mali_dxvk.warnings.is_empty(), "{:?}", mali_dxvk.warnings);

        let mali_gl = plan(&gl_facts, &GameSettings::default(), &mali_caps).unwrap();
        assert!(!mali_gl.use_turnip);
        assert!(!mali_gl.env.contains_key("TU_DEBUG"));
        assert!(!mali_gl.env.contains_key("ZINK_DEBUG"));
        assert!(mali_gl.warnings.is_empty(), "{:?}", mali_gl.warnings);

        // 2. Adreno device with kgsl accessible, but Turnip probe failed (e.g. unsupported GPU)
        //    -> auto must still fall back to usable system Vulkan.
        let mut unsupported_adreno = android_caps();
        unsupported_adreno.gpu = "Adreno (TM) 830".to_string();
        unsupported_adreno.kgsl_accessible = true;
        unsupported_adreno.turnip_vulkan = None;
        let p_adreno_fallback =
            plan(&dxvk_facts, &GameSettings::default(), &unsupported_adreno).unwrap();
        assert!(!p_adreno_fallback.use_turnip);
        assert!(
            p_adreno_fallback.warnings.is_empty(),
            "{:?}",
            p_adreno_fallback.warnings
        );

        // 3. Mali device with only Vulkan 1.1 system driver:
        //    - OpenGL/Zink (min 1.1) falls back cleanly with no warning.
        //    - DXVK (min 1.3) falls back to system Vulkan and emits a clear warning.
        let mut mali_vk11 = mali_caps.clone();
        mali_vk11.system_vulkan = Some(VulkanCaps {
            device_name: "Mali-G57 MC2".to_string(),
            api_version: 0x0040_1000,
            driver_version: 1,
            shader_int64: false,
            external_memory_ahb: true,
        });
        let p_mali_vk11_gl = plan(&gl_facts, &GameSettings::default(), &mali_vk11).unwrap();
        assert!(!p_mali_vk11_gl.use_turnip);
        assert!(
            p_mali_vk11_gl.warnings.is_empty(),
            "{:?}",
            p_mali_vk11_gl.warnings
        );
        let p_mali_vk11_dxvk = plan(&dxvk_facts, &GameSettings::default(), &mali_vk11).unwrap();
        assert!(!p_mali_vk11_dxvk.use_turnip);
        assert!(
            p_mali_vk11_dxvk
                .warnings
                .iter()
                .any(|w| w.contains("below backend requirements")),
            "{:?}",
            p_mali_vk11_dxvk.warnings
        );

        // 4. Both Turnip and system Vulkan probes failed -> false + clear warning.
        let mut no_vk = mali_caps.clone();
        no_vk.system_vulkan = None;
        let p_no_vk = plan(&dxvk_facts, &GameSettings::default(), &no_vk).unwrap();
        assert!(!p_no_vk.use_turnip);
        assert!(
            p_no_vk
                .warnings
                .iter()
                .any(|w| w.contains("Neither bundled Turnip nor system Vulkan is usable")),
            "{:?}",
            p_no_vk.warnings
        );

        // 5. Explicit turnip=on on Mali warns that kgsl is inaccessible (not just "not staged").
        let p_mali_forced = plan(
            &dxvk_facts,
            &GameSettings {
                turnip: TriState::On,
                ..GameSettings::default()
            },
            &mali_caps,
        )
        .unwrap();
        assert!(p_mali_forced.use_turnip);
        assert!(
            p_mali_forced
                .warnings
                .iter()
                .any(|w| w.contains("/dev/kgsl-3d0")),
            "{:?}",
            p_mali_forced.warnings
        );
    }

    #[test]
    fn mixed_arch_x64_launcher_still_stages_x86_cnc_ddraw_dxvk_and_fex_x87() {
        // 典型混合位宽汉化包：x64 启动器 + x86 游戏本体
        let mixed_ddraw_facts = GameFacts {
            schema_version: PROFILE_SCHEMA_VERSION,
            primary_executable: "Launcher_chs.exe".to_string(),
            executables: vec![
                ExecutableCandidate {
                    rel_path: "Launcher_chs.exe".to_string(),
                    arch: Some(ExecutableArch::X64),
                    score: 90,
                },
                ExecutableCandidate {
                    rel_path: "Game.exe".to_string(),
                    arch: Some(ExecutableArch::X86),
                    score: 60,
                },
            ],
            arch: ExecutableArch::X64,
            engine: EngineKind::Kirikiri,
            engine_version: None,
            archive_formats: vec![],
            detected_locale: TextLocale::SimplifiedChineseGbk,
            recommended_graphics: GraphicsPath::CncDdraw,
            proxy_dlls: vec!["version".to_string()],
            bundled_fonts: vec![],
            bundled_configs: BundledConfigs::default(),
            missing_runtime_dlls: Vec::new(),
            disc_images: vec![],
        };

        let p_ddraw = plan(&mixed_ddraw_facts, &GameSettings::default(), &android_caps()).unwrap();
        assert_eq!(p_ddraw.arch, ExecutableArch::X64);
        assert_eq!(p_ddraw.graphics, GraphicsPath::CncDdraw);
        assert!(p_ddraw.stage_files.iter().any(|s| {
            s.asset_id == "cnc-ddraw/ddraw.dll"
                && s.target_in_prefix == "drive_c/windows/syswow64/ddraw.dll"
        }));
        assert!(p_ddraw.write_files.iter().any(|w| {
            w.target_in_prefix == "drive_c/windows/syswow64/ddraw.ini"
        }));
        assert_eq!(
            p_ddraw.env.get("FEX_X87REDUCEDPRECISION").map(String::as_str),
            Some("1")
        );

        // x64 启动器 + Android ARM64 原生 x86 DXVK（即使未暂存 x64 DXVK 也不应丢失 32 位代理覆盖）
        let mut mixed_dxvk_facts = mixed_ddraw_facts;
        mixed_dxvk_facts.recommended_graphics = GraphicsPath::DxvkVulkan;
        let mut caps = android_caps();
        caps.available_components.dxvk_x86_native = true;
        caps.available_components.dxvk_x64 = false;

        let p_dxvk = plan(&mixed_dxvk_facts, &GameSettings::default(), &caps).unwrap();
        assert_eq!(
            p_dxvk.env.get("DXVK_WSI_DRIVER").map(String::as_str),
            Some("Umeshu")
        );
        assert!(p_dxvk.stage_files.iter().any(|s| {
            s.asset_id == "dxvk/x32-native/d3d11.dll"
                && s.target_in_prefix == "drive_c/windows/syswow64/d3d11.dll"
        }));
        let overrides = p_dxvk.env.get("WINEDLLOVERRIDES").unwrap();
        for dll in [
            "d3d8",
            "d3d9",
            "d3d10core",
            "d3d10",
            "d3d10_1",
            "d3d11",
            "dxgi",
        ] {
            assert!(
                overrides.split(';').any(|entry| entry == format!("{dll}=n,b")),
                "expected {dll}=n,b in WINEDLLOVERRIDES: {overrides}"
            );
        }
        assert!(
            p_dxvk
                .warnings
                .iter()
                .any(|w| w.contains("DXVK X64 DLLs are not staged"))
        );
    }
}
