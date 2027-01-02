# 上游源码、Wine 裁剪与构建打包规范

> 最后更新：2027-01-03 00:12 +08:00
> 覆盖范围：`upstream/`、`tools/`、`.github/workflows/`。
> 本文件只约束上游管理、裁剪规则、构建产物契约与脚本边界，文件落点见 [anchors.md](anchors.md)。

## 上游源码与版本固定规则

- MUST Wine（`https://github.com/Saramanda9988/wine`，分支 `umeshu-12.0`）、Mesa（`https://github.com/Saramanda9988/mesa`，分支 `umeshu-26.3.0`）、DXMT（`https://github.com/Saramanda9988/dxmt`，分支 `umeshu-0.81`）与 WineMetalGL（`https://github.com/Saramanda9988/WineMetalGL`，分支 `main`）在独立 fork 中维护，并通过 git submodule 固定在 `upstream/wine`、`upstream/mesa`、`upstream/dxmt` 与 `upstream/winemetalgl`；精确提交由主仓 gitlink 决定。
- MUST Wine 与 Mesa 的模块裁剪只通过 `configure` / Meson 构建开关与 `tools/wine_prune.py` 白名单进行，MUST NOT 直接删除 `upstream/wine` 或 `upstream/mesa` 中的上游源码目录。
- MUST FEX、DXVK（各 PE 架构共用版本和补丁）、MoltenVK、`cnc-ddraw`、FreeType、FFmpeg、`zstd`、`timgm6mb` 不直接修改上游源码本身，不将完整上游源码提交入主仓；所有改动必须以有序补丁存放于 `upstream/<名称>/patches/`，且版本标签、精确提交号（或 SHA-256）与许可声明统一固定在 `upstream/versions.toml`。
- MUST 升级任一上游组件时，同时更新 `upstream/versions.toml`、重验 `upstream/<名称>/patches/` 可干净应用，并核对对应第三方许可合规性。
- MUST `tools/upstream.py fetch` 绝不重置开发者本地已有修改（并对拉取瞬时 HTTP 错误自动重试）；版本校验通过 `verify-pins` 进行。

## Wine 裁剪、运行时不变量与体积约束

- MUST 修改 Wine 保留模块列表（含 `winmmbase` 防本地代理递归、`d2d1`/`oleacc`/`xaudio2_8`/`hhctrl`/`winspool.drv` 等兼容必需模块）、NLS 代码页（含 `c_10000.nls`）或伪 DLL 同步规则时，统一维护 `tools/wine_prune.py` 中的白名单，保持自动 `IMPORTS` 传递闭包无悬空依赖。
- MUST 每次修改裁剪配置或升级 `upstream/wine` 后，必须同时通过 Android 与 macOS 两个目标的裁剪校验（`python3 tools/wine_prune.py verify` 与 `--platform macos verify`，`verify.py host` 在存在 `upstream/wine/configure.ac` 时自动执行）。
- MUST 保持 `upstream/wine` fork（`umeshu-12.0`）的核心通用运行时行为在 Android 与 macOS 同步演进，不引入仅单端生效的隐式契约漂移（包括 `win32u` 非客户区/字体度量缓存与空消息轮询零超时 `NtDelayExecution`、`NtCreateTimer2` + 普通定时器 1 ms 下限 + `umeshu-sync` ABI v2 定时器交接、`winmmbase` 拆分、`dsdmo` 实时 DSP、以及 `wineaaudio`/`winecoreaudio`/`winegstreamer`/`quartz` 音视频修复）。
- MUST 遵守各组件体积与优化分级原则：
  - Android PE 映像按 512 字节文件对齐链接，关闭 Win16 与无关语种目录（`--disable-win16`、`--disable-po`）；
  - Wine 默认 `-Os`；FFmpeg 通过共享配置 `tools/ffmpeg_config.py` 同时服务 Android 与 macOS 构建，保留默认解码速度优化并以编解码器/组件白名单控制体积；FreeType / DXVK / Turnip 使用尺寸优先配置；Rust release 使用 `opt-level = "s"` + thin LTO + `strip = "symbols"`；
  - FEX 保持 `-O3` 运行性能，仅做符号剥离，不得为了体积牺牲转译热路径优化。

## 构建、打包与产物契约

- MUST 由同一 Wine 源码生成供两端使用的基础前缀模板，打包时分别配置驱动。模板须去除构建主机的信息与平台二进制文件。
- MUST Android 发布包同时提供 ARM64EC 与 x64 DXVK。ARM64EC DLL 必须具备实际的 ARM64EC 代码范围。
- MUST 保持 Android 单一全量产物契约：
  - Maven 唯一运行时产物 `io.umeshu:umeshu-runtime`，附带独立插件 APK 与验证示例 APK；
  - 内置运行时归档 `umeshu-runtime-bundle.zip.zst` 以固定顺序排列相似的 Wine 模块，以 `ZIP_STORED` 打包后使用 8 MiB 窗口进行单帧 Zstandard 压缩，清单 `umeshu-runtime-bundle.json` 中的大小与 SHA-256 必须与同一次构建的压缩归档严格一致。
- MUST 保持 macOS 归档产物契约：归档清单（`manifest.json`）明确记录 `framework`、`player_app`、`bin/umeshu-backend` 与 `runtime/display/` 等组件状态，保留 `.framework` 符号链接与可执行权限；`tools/build_macos.py` 同时维护原生 MIDI 与 FFmpeg 构建及运行时检查。
- MUST macOS 每次发布仅提供一个桌面归档。默认使用 Finder 可解压的 `.tar.xz`，手动构建可通过 `macos_archive` 指定 `zst` 或 `gz`。用 `tools/archive_macos.py` 归档并解压，逐项核对文件 SHA-256、权限与符号链接目标，重新验证代码签名。发布阶段须比对构建机输出的归档 SHA-256。
- MUST 保留 Wine PE 的 `winemetal.so` 与原生 ARM64 的 `winemetal.dylib` 两个入口。两者通过各自的运行时搜索目录加载 `@rpath/libdxmt_airconv.dylib`，共用一份 AIR 转换器与 LLVM。使用仓库固定版本的 Zstandard 静态库并随包提供 `LICENSE.zstd`。构建和打包时须核对依赖关系、最低系统版本与签名。
- MUST macOS 发行包同时包含 x86 代理、Wine 桥、六个 ARM64 原生 DXMT 动态库、x32、ARM64EC 与 x64 PE 组件及 WineMetal。打包检查应验证各组件架构、ARM64EC 的 CHPE 元数据、Wine 内置 DLL 标记和动态库依赖。发布时应从归档目录加载原生后端并确认类型，缺少任一组件或加载失败均应终止发布。
- MUST macOS 发布包从 `upstream/winemetalgl` 固定提交构建 `winemetalgl_core`，仅将 ARM64 原生库、来源和许可文件置于 `runtime/winemetalgl/`。两种位数的客体继续使用 Wine 内置 OpenGL 模块。用 `WINEMETALGL_CRASH_HANDLER=0` 关闭上游异常处理，保留 Wine 的进程异常机制。
- MUST 在打包时检查 WineMetalGL 架构、依赖、签名、许可、来源和驱动 ABI。发布测试应在有 Metal 设备的主机上检查 x86 与 x64 的实际渲染器、像素回读和宿主画面。缺少 Metal 设备时须标注硬件测试未执行。开发包可设置 `REQUIRE_WINEMETALGL=0` 省略整个组件，存在的组件仍需验证。
- MUST 打包脚本（`tools/build_android.py`、`tools/build_macos.py`、`tools/archive_macos.py`、`tools/build_prefix_template.py`、`tools/prebuilt_store.py`）与 `.github/workflows/{release,prebuilt-shared,prebuilt-android,prebuilt-macos}.yml` 保持单一真源，避免 CI 中手写与本地脚本漂移的重复构建逻辑。
- MUST 上游与运行时预编译组件通过 `tools/prebuilt_store.py` 按确定性内容指纹（含 submodule gitlink、工具链版本与 `umeshu_guest.h`/`umeshu-protocol` 等 C ABI 输入哈希）发布到 GHCR OCI（`ghcr.io/<owner>/umeshu-prebuilt`），各组件支持通过 `prebuilt-{shared,android,macos}.yml` 独立触发或由 `release.yml` 按需复用；主仓发布阶段不得将重型预编译组件或跨 job 中转产物写入 10 GB 配额的 `actions/cache`。
- MUST 修改 `tools/*.py` 或 `tests/test_*.py` 后，须通过 `python3 tools/verify.py host` 中的 `python-syntax` 与全部 Python 单元测试。
- SHOULD 构建脚本对缺失的本机工具链或未暂存的上游资产给出清晰可操作的错误提示（如 `check-env`），不静默跳过关键步骤产出残缺包。
