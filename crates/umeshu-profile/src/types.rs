//! `umeshu-profile` v1 数据模型与枚举定义。

use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::fmt;

/// 当前配置与识别结果的模式版本号。
pub const PROFILE_SCHEMA_VERSION: u32 = 1;

const fn default_profile_schema_version() -> u32 {
    PROFILE_SCHEMA_VERSION
}

/// 目标可执行文件的 CPU 架构。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ExecutableArch {
    /// 32 位 x86（PE Machine `0x014c`，在 Wine 11 新式 WoW64 + `libwow64fex.dll` 下运行）。
    X86,
    /// 64 位 x86_64（PE Machine `0x8664`，在 Wine 11 ARM64EC + `libarm64ecfex.dll` 下运行）。
    X64,
}

/// 非 Unicode 32 位程序所需的系统区域与多字节代码页。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum TextLocale {
    /// 日文原版视觉小说（Shift-JIS / CP932）。
    #[serde(rename = "ja_jp_sjis")]
    JapaneseShiftJis,
    /// 简体中文汉化补丁或国产作品（GBK / CP936）。
    #[serde(rename = "zh_cn_gbk")]
    SimplifiedChineseGbk,
    /// 繁体中文版本或汉化补丁（Big5 / CP950）。
    #[serde(rename = "zh_tw_big5")]
    TraditionalChineseBig5,
    /// 现代引擎（如 Unity）默认 UTF-8。
    #[serde(rename = "utf8")]
    Utf8,
}

impl TextLocale {
    /// 返回传递给 Wine 进程的 `LC_ALL` / `LANG` 环境变量值。
    #[must_use]
    pub const fn wine_lc_all(self) -> &'static str {
        match self {
            Self::JapaneseShiftJis => "ja_JP.UTF-8",
            Self::SimplifiedChineseGbk => "zh_CN.UTF-8",
            Self::TraditionalChineseBig5 => "zh_TW.UTF-8",
            Self::Utf8 => "en_US.UTF-8",
        }
    }

    /// 返回对应的 Windows ANSI 代码页编号。
    #[must_use]
    pub const fn codepage(self) -> u32 {
        match self {
            Self::JapaneseShiftJis => 932,
            Self::SimplifiedChineseGbk => 936,
            Self::TraditionalChineseBig5 => 950,
            Self::Utf8 => 65001,
        }
    }

    /// 返回序列化的标准标识符。
    #[must_use]
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::JapaneseShiftJis => "ja_jp_sjis",
            Self::SimplifiedChineseGbk => "zh_cn_gbk",
            Self::TraditionalChineseBig5 => "zh_tw_big5",
            Self::Utf8 => "utf8",
        }
    }
}

/// 识别出的游戏引擎家族。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum EngineKind {
    /// 吉里吉里 2 / 吉里吉里 Z（`.xp3` 封包）。
    Kirikiri,
    /// VisualArts SiglusEngine。
    #[serde(alias = "siglus")]
    SiglusEngine,
    /// BGI / Ethornell（`BGI.*` / `.arc`）。
    Bgi,
    /// Artemis Engine（`.pfs`）。
    Artemis,
    /// CatSystem2（`.int` + `cs2.exe`）。
    CatSystem2,
    /// Cyberworks CSystem。
    CSystem,
    /// Unity（Mono 脚本后端）。
    UnityMono,
    /// Unity（IL2CPP 原生编译后端）。
    #[serde(rename = "unity_il2cpp", alias = "unity_il2_cpp")]
    UnityIl2Cpp,
    /// 未命中特定规则的通用 Windows 程序。
    GenericWindows,
    /// VisualArt’s RealLive 与 AVG32。
    RealLive,
    /// YU-RIS（YPF）。
    YuRis,
    /// QLIE FilePack。
    Qlie,
    /// Majiro Script Engine。
    Majiro,
    /// AliceSoft System 3、4 与 5。
    AliceSoft,
    /// Softpal 与 Amuse Craft。
    Softpal,
    /// LiveMaker。
    LiveMaker,
    /// FAVORITE FVP。
    Favorite,
    /// WillPlus AdvHD 与 RioShiina。
    AdvHd,
    /// light Malie System。
    Malie,
    /// Giga NeXAS。
    Nexas,
    /// Entis GLS。
    EntisGls,
    /// NScripter、ONScripter 与 Ponscripter。
    Nscripter,
    /// ExHIBIT 与 Retouch。
    ExHibit,
    /// Nitroplus NPA。
    Nitroplus,
    /// Prototype LucaSystem。
    LucaSystem,
    /// Escu:de。
    Escude,
    /// Purple software CMVS。
    Cmvs,
    /// Ren'Py。
    RenPy,
    /// RPG Maker 系列。
    RpgMaker,
    /// Godot Engine。
    Godot,
    /// TyranoBuilder 与 TyranoScript。
    Tyrano,
}

impl EngineKind {
    /// 返回与 v1 JSON 一致的引擎名称。
    #[must_use]
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Kirikiri => "kirikiri",
            Self::SiglusEngine => "siglus_engine",
            Self::Bgi => "bgi",
            Self::Artemis => "artemis",
            Self::CatSystem2 => "cat_system2",
            Self::CSystem => "c_system",
            Self::UnityMono => "unity_mono",
            Self::UnityIl2Cpp => "unity_il2cpp",
            Self::GenericWindows => "generic_windows",
            Self::RealLive => "real_live",
            Self::YuRis => "yu_ris",
            Self::Qlie => "qlie",
            Self::Majiro => "majiro",
            Self::AliceSoft => "alice_soft",
            Self::Softpal => "softpal",
            Self::LiveMaker => "live_maker",
            Self::Favorite => "favorite",
            Self::AdvHd => "adv_hd",
            Self::Malie => "malie",
            Self::Nexas => "nexas",
            Self::EntisGls => "entis_gls",
            Self::Nscripter => "nscripter",
            Self::ExHibit => "ex_hibit",
            Self::Nitroplus => "nitroplus",
            Self::LucaSystem => "luca_system",
            Self::Escude => "escude",
            Self::Cmvs => "cmvs",
            Self::RenPy => "ren_py",
            Self::RpgMaker => "rpg_maker",
            Self::Godot => "godot",
            Self::Tyrano => "tyrano",
        }
    }
}

/// 推荐或解析出的图形呈现通路。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum GraphicsPath {
    /// 纯 GDI / 窗口表面脏区直通。
    GdiDirtySurface,
    /// 预装 `cnc-ddraw`（GDI 渲染器 + 脏区补丁）。
    CncDdraw,
    /// 启用 DXVK，通过 Wine 显示驱动创建 Vulkan 表面。
    DxvkVulkan,
    /// macOS 上通过 DXMT 将 Direct3D 转换为 Metal。
    DxmtMetal,
    /// 桌面 OpenGL 通过 `umeshu-gl` + Mesa Zink 转译到 Vulkan。
    #[serde(rename = "opengl_vulkan", alias = "open_gl_vulkan")]
    OpenGlVulkan,
}

/// 用户可指定的图形通路覆盖项。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum GraphicsOverride {
    /// 跟随引擎识别推荐值。
    #[default]
    Auto,
    /// 强制使用纯 GDI 通路。
    Gdi,
    /// 强制使用 `cnc-ddraw` 通路。
    CncDdraw,
    /// 强制使用 DXVK Vulkan 通路。
    Dxvk,
    /// 强制使用 DXMT Metal。
    Dxmt,
    /// 强制使用原生 OpenGL（Zink -> Vulkan）通路。
    #[serde(rename = "opengl", alias = "open_gl")]
    OpenGl,
}

/// 宿主画面缩放策略。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum ScalingMode {
    /// 等比适应视图，保留黑边。
    #[default]
    Fit,
    /// 等比整数倍像素缩放。
    Integer,
    /// 拉伸铺满整个视图。
    Stretch,
    /// 保持纵横比并居中铺满视图，裁剪超出视图的部分。
    #[serde(rename = "fill")]
    Fill,
}

/// 后处理超分辨率滤镜模式。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
#[repr(u32)]
pub enum UpscalerMode {
    /// 关闭超分辨率滤镜。
    #[default]
    Off = 0,
    /// FSR 1.0 空间上采样与锐化。
    Fsr1 = 1,
    /// Anime4K 快速模式。
    Anime4kFast = 2,
}

impl UpscalerMode {
    /// 配置文件中的模式名称。
    #[must_use]
    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Off => "off",
            Self::Fsr1 => "fsr1",
            Self::Anime4kFast => "anime4k_fast",
        }
    }

    /// 宿主 C 接口使用的模式编号。
    #[must_use]
    pub const fn to_raw(self) -> u32 {
        self as u32
    }

    /// 解析宿主传入的模式编号。
    #[must_use]
    pub const fn from_raw(raw: u32) -> Option<Self> {
        match raw {
            0 => Some(Self::Off),
            1 => Some(Self::Fsr1),
            2 => Some(Self::Anime4kFast),
            _ => None,
        }
    }
}

/// 游戏窗口展示模式偏好。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum WindowMode {
    /// 交由引擎与图形后端默认决定。
    #[default]
    Auto,
    /// 优先全屏运行。
    Fullscreen,
    /// 优先窗口化运行。
    Windowed,
}

/// 字形抗锯齿平滑策略。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum FontSmoothing {
    /// 保持游戏与 Wine 默认行为。
    #[default]
    Game,
    /// 强制开启字形平滑。
    On,
    /// 强制关闭字形平滑。
    Off,
}

/// 音频输出驱动选择。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum AudioDriver {
    /// 按宿主平台自动选择默认音频后端。
    #[default]
    Auto,
    /// Android AAudio 后端。
    #[serde(rename = "aaudio", alias = "a_audio")]
    AAudio,
    /// 禁用音频输出。
    Disabled,
}

/// 触控输入映射模式。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum TouchMode {
    /// 触点直接映射到游戏画面坐标。
    #[default]
    Direct,
    /// 触控板相对光标模式。
    Trackpad,
}

/// 屏幕方向偏好。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum Orientation {
    /// 跟随设备或应用默认方向。
    #[default]
    Auto,
    /// 锁定横屏。
    Landscape,
    /// 锁定竖屏。
    Portrait,
}

/// 视觉小说快进键触发方式。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum FastForwardMode {
    /// 按住期间快进，松开停止。
    #[default]
    Hold,
    /// 点击切换快进开关状态。
    Toggle,
}

/// 通用的三态开关（自动 / 强制开启 / 强制关闭）。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Default, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum TriState {
    /// 按设备能力与引擎规则自动决定。
    #[default]
    Auto,
    /// 强制开启。
    On,
    /// 强制关闭。
    Off,
}

/// 像素分辨率尺寸。
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, Serialize, Deserialize)]
pub struct Resolution {
    /// 宽度（像素）。
    pub width: u32,
    /// 高度（像素）。
    pub height: u32,
}

/// 扫描发现的候选可执行文件条目。
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct ExecutableCandidate {
    /// 相对于游戏根目录的路径（使用 `/` 分隔）。
    pub rel_path: String,
    /// 从 PE 头部解析出的架构，无法识别时为 `None`。
    pub arch: Option<ExecutableArch>,
    /// 主程序启发式评分（越高越优先）。
    pub score: i32,
}

/// 游戏目录中随包附带的图形配置文件摘要。
#[derive(Debug, Clone, PartialEq, Eq, Default, Serialize, Deserialize)]
#[serde(default)]
pub struct BundledConfigs {
    /// 游戏根目录是否存在 `ddraw.ini`。
    pub has_ddraw_ini: bool,
    /// 游戏根目录是否存在 `dxvk.conf`。
    pub has_dxvk_conf: bool,
    /// 若根目录存在且不超过 64 KiB，则保存按 UTF-8 宽容解码的 `ddraw.ini` 原始内容。
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub ddraw_ini_content: Option<String>,
}

/// 游戏目录自动识别得到的只读事实集合。
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct GameFacts {
    /// 模式版本号，固定为 [`PROFILE_SCHEMA_VERSION`]。
    #[serde(default = "default_profile_schema_version")]
    pub schema_version: u32,
    /// 启发式选出的默认主程序相对路径。
    pub primary_executable: String,
    /// 所有候选可执行文件，按分数降序、相对路径升序排列。
    #[serde(default)]
    pub executables: Vec<ExecutableCandidate>,
    /// 默认主程序的 CPU 架构。
    pub arch: ExecutableArch,
    /// 识别出的游戏引擎家族。
    pub engine: EngineKind,
    /// 引擎分支或特征封包版本，例如 `kirikiri_z`、`yuris_481`。
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub engine_version: Option<String>,
    /// 识别到的封包格式，包含中间件格式，按名称升序排列且去重。
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub archive_formats: Vec<String>,
    /// 推测的默认文本区域编码。
    pub detected_locale: TextLocale,
    /// 推荐使用的图形呈现通路。
    pub recommended_graphics: GraphicsPath,
    /// 游戏根目录实际存在的常见代理 Hook DLL 名称（不含 `.dll`，不包含自动推导的图形后端 DLL）。
    #[serde(default)]
    pub proxy_dlls: Vec<String>,
    /// 扫描深度 2 以内发现的随包字体相对路径（`.ttf` / `.otf` / `.ttc`），按稳定顺序排列。
    #[serde(default)]
    pub bundled_fonts: Vec<String>,
    /// 游戏目录自带的图形配置文件状态与内容。
    #[serde(default)]
    pub bundled_configs: BundledConfigs,
    /// 主程序或伴随程序常规导入或延迟导入、且游戏未随附的运行库模块。
    #[serde(default, skip_serializing_if = "Vec::is_empty")]
    pub missing_runtime_dlls: Vec<String>,
    /// 扫描深度 2 以内发现的光盘镜像相对路径（`.iso` / `.cue` / `.mdf` / `.mds` / `.img`）。
    #[serde(default)]
    pub disc_images: Vec<String>,
}

/// 面向管理器持久化与界面编辑的单游戏用户设置。
///
/// 所有字段均可缺省，反序列化缺失字段时自动填充默认值。
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(default)]
pub struct GameSettings {
    /// 模式版本号，默认为 [`PROFILE_SCHEMA_VERSION`]。
    pub schema_version: u32,
    /// 覆盖默认主程序路径（相对游戏根目录）；`None` 表示使用 [`GameFacts::primary_executable`]。
    pub executable: Option<String>,
    /// 覆盖工作目录（相对游戏根目录）；`None` 表示游戏根目录 `"."`。
    pub working_dir: Option<String>,
    /// Wine 对游戏报告的 Windows 版本，缺省时采用 prefix 默认值。
    #[serde(default)]
    pub windows_version: Option<String>,
    /// 覆盖文本区域与代码页；`None` 表示使用 [`GameFacts::detected_locale`]。
    pub text_locale: Option<TextLocale>,
    /// 传递给游戏主程序的附加命令行参数。
    pub extra_args: Vec<String>,
    /// 额外的 Wine DLL 覆盖规则（模块名 -> 加载策略，例如 `"version" -> "n,b"`）。
    pub dll_overrides: BTreeMap<String, String>,
    /// 额外的进程环境变量覆盖（最后生效）。
    pub env_overrides: BTreeMap<String, String>,
    /// 指定 Wine prefix 标识；`None` 时由执行器或默认策略分配。
    pub prefix_id: Option<String>,
    /// 用户指定挂载的光盘镜像列表。
    pub disc_images: Vec<String>,
    /// 虚拟桌面分辨率；`None` 表示按宿主屏幕自动决定。
    pub virtual_desktop: Option<Resolution>,
    /// 传递给游戏或 `cnc-ddraw` 的目标分辨率；`None` 表示保持游戏默认。
    pub game_resolution: Option<Resolution>,
    /// 窗口化或全屏偏好。
    pub window_mode: WindowMode,
    /// 宿主呈现缩放模式。
    pub scaling: ScalingMode,
    /// 超分辨率滤镜选择。
    pub upscaler: UpscalerMode,
    /// 帧率上限设置：`None` 表示自动默认 60 FPS，`Some(0)` 表示不限帧，
    /// `Some(n)` 会被限制到 `15..=120` 范围内。
    pub frame_rate_cap: Option<u32>,
    /// 图形通路覆盖选项。
    pub graphics_override: GraphicsOverride,
    /// 字体别名覆盖映射（例如 `"MS Gothic" -> "Noto Sans CJK JP"`；`"auto"` 表示不覆盖）。
    pub font_map: BTreeMap<String, String>,
    /// 字形平滑抗锯齿策略。
    pub font_smoothing: FontSmoothing,
    /// 音频输出驱动选择。
    pub audio_driver: AudioDriver,
    /// 触控输入映射方式。
    pub touch_mode: TouchMode,
    /// 屏幕方向偏好。
    pub orientation: Orientation,
    /// 快进键触发模式。
    pub fast_forward_mode: FastForwardMode,
    /// 是否启用 Turnip Vulkan 驱动。
    pub turnip: TriState,
    /// 覆盖 `TU_DEBUG` 环境变量；`None` 表示使用默认策略，空字符串表示显式不设置。
    pub turnip_debug: Option<String>,
    /// 是否启用 FEX 严格内存序（TSO）。
    pub fex_tso: TriState,
    /// 是否启用 FEX 64 位精度模拟 x87 浮点。
    pub fex_x87_reduced_precision: TriState,
    /// 额外的 `dxvk.conf` 键值对覆盖。
    pub dxvk_conf_overrides: BTreeMap<String, String>,
    /// 额外的 dxmt.conf 键值对覆盖。
    #[serde(default)]
    pub dxmt_conf_overrides: BTreeMap<String, String>,
    /// 覆盖 `WINEDEBUG` 环境变量；`None` 时默认使用 `"-all,err+all"`。
    pub wine_debug: Option<String>,
}

impl Default for GameSettings {
    fn default() -> Self {
        Self {
            schema_version: PROFILE_SCHEMA_VERSION,
            executable: None,
            working_dir: None,
            text_locale: None,
            windows_version: None,
            extra_args: Vec::new(),
            dll_overrides: BTreeMap::new(),
            env_overrides: BTreeMap::new(),
            prefix_id: None,
            disc_images: Vec::new(),
            virtual_desktop: None,
            game_resolution: None,
            window_mode: WindowMode::Auto,
            scaling: ScalingMode::Fit,
            upscaler: UpscalerMode::Off,
            frame_rate_cap: None,
            graphics_override: GraphicsOverride::Auto,
            font_map: BTreeMap::new(),
            font_smoothing: FontSmoothing::Game,
            audio_driver: AudioDriver::Auto,
            touch_mode: TouchMode::Direct,
            orientation: Orientation::Auto,
            fast_forward_mode: FastForwardMode::Hold,
            turnip: TriState::Auto,
            turnip_debug: None,
            fex_tso: TriState::Auto,
            fex_x87_reduced_precision: TriState::Auto,
            dxvk_conf_overrides: BTreeMap::new(),
            dxmt_conf_overrides: BTreeMap::new(),
            wine_debug: None,
        }
    }
}

/// 旧版配置或 v1 组合配置迁移后的完整结果。
#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
pub struct MigratedProfile {
    /// 识别出的游戏事实信息。
    pub facts: GameFacts,
    /// 迁移或保留下来的用户设置。
    #[serde(default)]
    pub settings: GameSettings,
}

/// 供纯内存规则引擎匹配的目录项摘要（便于无磁盘单元测试）。
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ScannedEntry {
    /// 相对游戏根目录的路径（使用 `/` 分隔）。
    pub rel_path: String,
    /// 若为 `.exe` 文件，解析出的 PE 架构。
    pub pe_arch: Option<ExecutableArch>,
}

/// 目录扫描、指纹识别与配置迁移错误。
#[derive(Debug)]
pub enum ProfileError {
    /// 文件系统读取失败。
    Io(std::io::Error),
    /// 目录内未找到任何可启动的 `.exe` 主程序。
    NoExecutableFound,
    /// 输入 JSON 解析失败或结构不符合预期。
    InvalidJson(String),
    /// 输入数据声明了当前版本不支持的 `schema_version`。
    UnsupportedSchemaVersion(u32),
    /// 配置语义非法（例如主程序路径为空）。
    InvalidProfile(String),
}

impl fmt::Display for ProfileError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Io(err) => write!(f, "I/O error: {err}"),
            Self::NoExecutableFound => write!(f, "no Windows executable found in game directory"),
            Self::InvalidJson(msg) => write!(f, "invalid profile JSON: {msg}"),
            Self::UnsupportedSchemaVersion(ver) => write!(
                f,
                "unsupported profile schema_version {ver} (supported: {PROFILE_SCHEMA_VERSION})"
            ),
            Self::InvalidProfile(msg) => write!(f, "invalid profile data: {msg}"),
        }
    }
}

impl std::error::Error for ProfileError {
    fn source(&self) -> Option<&(dyn std::error::Error + 'static)> {
        match self {
            Self::Io(err) => Some(err),
            _ => None,
        }
    }
}

impl From<std::io::Error> for ProfileError {
    fn from(err: std::io::Error) -> Self {
        Self::Io(err)
    }
}
