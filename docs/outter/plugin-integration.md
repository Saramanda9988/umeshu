# 游戏管理器接入 Umeshu

> 最后更新：2027-01-02 17:37 +08:00

游戏管理器保存游戏库、用户设置和所选后端。Umeshu 识别 Windows 主程序，依据游戏特征与设备能力生成 `LaunchPlan`，为每款游戏准备 Wine prefix，并报告会话状态。管理器应分别记录后端标识、协议版本和游戏位数。协议版本相同的后端仍可能具备不同的组件。

| 接入方式 | 管理器与后端如何通信 | 游戏画面与数据归属 |
| --- | --- | --- |
| LunaBox 手机端嵌入 AAR | 在应用进程中调用 Kotlin 接口，通过 `UmeshuSessions` 控制全屏会话，或通过 `GameHandle` 控制嵌入视图 | AAR 提供游戏 Activity 和 `UmeshuSurfaceView`，LunaBox 管理自己的 prefix 与组件目录 |
| 第三方 Android 管理器安装插件 APK | 通过包管理器发现服务，以 AIDL 查询和控制，通过 Activity 启动游戏 | 插件导出 AAR 的游戏 Activity，持有自己的 prefix 和日志 |
| macOS 管理器嵌入 `UmeshuRuntime.framework` | 通过 C ABI 调用宿主接口 | 管理器在自己的窗口中嵌入 `UmeshuMetalView` |
| macOS 管理器启动 `UmeshuPlayer.app` | 启动包内的 `umeshu-player` 进程 | 原生播放器管理独立窗口、菜单栏和悬浮 HUD |
| LunaBox 在 macOS Apple Silicon 上调用 `umeshu-backend` | 执行本机程序，使用 JSON 查询，使用逐行 JSON（NDJSON）控制进程 | Wine 提供桌面窗口，管理器指定游戏目录和 prefix 根目录 |

Android CI 将单一全量运行时模块归入 `umeshu-aar-arm64-v8a`（对应唯一 Maven 产物 `io.umeshu:umeshu-runtime`），将自包含独立插件和移动示例分别归入 `umeshu-plugin-apk-arm64-v8a` 和 `umeshu-mobile-arm64-v8a`。GitHub Release 提供 `umeshu-maven-repo-<tag>.tar.gz`、`umeshu-runtime-<tag>.aar`、独立插件与示例 APK、macOS 归档（默认 `umeshu-desktop-macos-arm64-<tag>.tar.xz`） 和 `SHA256SUMS.txt`。

**Android 开箱即用的单包结构。** 系统对可写目录中的本机可执行文件施加执行限制。单一 AAR（`io.umeshu:umeshu-runtime`）在 `jni/arm64-v8a/` 中内置 7 个 Rust 原生库（`libumeshu_host.so`、`libumeshu_display.so`、`libumeshu_audio.so`、`libumeshu_midi.so`、`libumeshu_media.so`、`libumeshu_sync.so`、`libumeshu_gl.so`）、JNI（`libumeshu_android_jni.so`）、`libumeshu_vk_loader.so`、Turnip（`libvulkan_freedreno.so`）、ARM64 原生 DXVK（`libdxvk_*.so`、`libwine_dxvk_native.so`）以及 Wine 的 `libwine_unix.so`、`libwineserver.so`、`libwine_*.so`、FreeType 与裁剪版 FFmpeg，随 APK 安装到 `applicationInfo.nativeLibraryDir`。同时在 `assets/runtime/` 中内置 `umeshu-runtime-bundle.zip.zst` 与 `umeshu-runtime-bundle.json`（含 Wine PE、FEX x86/x64、DXVK x32/x32-native/x64、cnc-ddraw 和 `TimGM6mb.sf2` MIDI 音色库）。首次调用 `backendInfo()`、`deviceCaps()` 或启动游戏时，运行时自动按版本戳将内嵌归档原子解压到 `wineDir`、`fexDir` 和 `runtimeDir`，宿主管理器无需自行下载或拼装组件；如需替换单个组件（例如自定义 Turnip 驱动或音色库），仍可通过 `rt.components` 覆盖安装。

## 1. Android AAR 嵌入接入（LunaBox 手机端）

在 Umeshu 的 `platforms/android/` 目录执行下列命令，将单一全量 release AAR 发布到本机 Maven 仓库（默认版本 `0.1.0`，可用 `-PumeshuVersion=<ver>` 指定）。发布前按 CI 的步骤准备 `:umeshu` 的原生库与 `target/runtime-bundle/`。消费方在 Gradle 设置的 `dependencyResolutionManagement.repositories` 中加入 `mavenLocal()`。

```sh
./gradlew :umeshu:publishToMavenLocal
```

也可下载 Release 中的 `umeshu-maven-repo` 归档，解压到本机目录。在宿主的 Gradle 设置中注册含有 `io/` 子目录的仓库根目录，即可仅引入**一个依赖**：

```kotlin
dependencyResolutionManagement {
    repositories {
        maven { url = uri("<dir>") }
    }
}
```

宿主应用模块使用以下 Kotlin DSL 配置：

```kotlin
dependencies {
    implementation("io.umeshu:umeshu-runtime:0.1.0")
}

android {
    defaultConfig {
        minSdk = 33
        ndk { abiFilters += "arm64-v8a" }
    }
    packaging { jniLibs { useLegacyPackaging = true } }
    androidResources { noCompress += "zst" }
}
```

将 `android:extractNativeLibs="true"` 设在宿主清单的 `<application>` 上，使系统在安装时提取原生库，供 Wine 按文件名启动加载器和 wineserver。

**使用全屏 Activity。** AAR 提供 `io.umeshu.runtime.ui.UmeshuGameActivity`（默认保持屏幕常亮并适配全面屏刘海区域），其清单默认仅允许宿主应用启动该窗口。宿主可在 `Application.onCreate` 中调用 `UmeshuSessions.configure` 设置组件和 prefix 目录。首次调用 `runtime(context)` 时创建进程共享的运行时，组件安装也使用该实例。

```kotlin
UmeshuSessions.configure { app ->
    UmeshuRuntimeConfig.forRoot(app, File(app.filesDir, "umeshu"))
}
```

以下示例从宿主 Activity 启动游戏。宿主在主线程收到退出报告，通过会话标识找到对应的游戏。宿主在创建时注册监听器，在销毁时调用 `UmeshuSessions.removeListener(listener)`。

```kotlin
import android.app.Activity
import io.umeshu.runtime.ui.*
import java.io.File

fun observeExits(reportExit: (UmeshuSessionResult) -> Unit): UmeshuSessionListener {
    val listener = object : UmeshuSessionListener {
        override fun onExit(sessionId: String, result: UmeshuSessionResult) = reportExit(result)
    }
    UmeshuSessions.addListener(listener)
    return listener
}

fun launchFullscreen(context: Activity, dir: File) {
    val request = UmeshuLaunchRequest(title = dir.name, gameDir = dir.absolutePath)
    context.startActivity(request.toIntent(context))
}
```

`onLifecycle` 报告状态变化，`onFrame` 每个会话每秒最多报告两次帧统计。宿主可通过 `UmeshuSessions.activeSession()` 查询当前会话，通过 `UmeshuSessions.activeDiagnostics(sessionId)` 轮询运行期结构化诊断快照，通过 `updateLiveSettings` 调整显示设置，通过 `stopSession` 请求退出。使用 Activity 结果的宿主可通过 `UmeshuSessionResult.fromIntent(data)` 解析退出报告。

**在自定义界面嵌入视图。** 宿主也可自行创建 `DefaultUmeshuRuntime`，将挂载到界面的 `UmeshuSurfaceView` 交给它。使用全量 AAR 时，首次调用 `backendInfo()`、`deviceCaps()` 或启动游戏会自动解压内置组件包，无需手动安装组件；下面仅展示常规启动与实时调节用法（高级场景仍可通过 `rt.components.installFile` / `installZipArchive` 覆盖单个组件）。

```kotlin
import android.content.Context
import io.umeshu.runtime.*
import java.io.File

fun openRuntime(context: Context): UmeshuRuntime {
    val config = UmeshuRuntimeConfig.forRoot(context, File(context.filesDir, "umeshu"))
    return DefaultUmeshuRuntime(context, config)
}

fun startGame(rt: UmeshuRuntime, dir: File, view: UmeshuSurfaceView,
              settings: GameSettings, hooks: UmeshuHooks): GameHandle {
    val info = rt.backendInfo()
    val facts = rt.detect(dir, hooks).getOrThrow()
    val missing = if (facts.arch == "x86") info.readiness.missingForX86
                  else info.readiness.missingForX64
    check(missing.isEmpty()) { missing.joinToString() }
    val base = rt.plan(facts, settings, rt.deviceCaps()).getOrThrow()
    val plan = rt.applyOverrides(base, LaunchOverrides(scaling = ScalingMode.FIT)).getOrThrow()
    return rt.launch(dir.name, dir, plan, view, hooks)
}

// 设置界面打开时读取字段定义。收到 Running 状态后，响应用户的帧率与缩放选择。
fun settingsFor(rt: UmeshuRuntime) = rt.settingsSchema().getOrThrow()
fun updateDisplay(handle: GameHandle) =
    handle.updateLiveSettings(LiveSettingsPatch(frameRateCap = 45, scaling = ScalingMode.INTEGER))
```

`applyOverrides` 验证合并后的计划。`launch` 异步准备 prefix 并返回句柄。管理器通过 `UmeshuHooks` 介入准备流程和更新界面。实现 `UmeshuDiagnosticListener` 后，主线程会收到事件 JSON。使用 `(handle as? DiagnosticSource)?.diagnosticSnapshot()` 可查询会话快照。结束状态中的 `SessionDiagnostics` 保留 `missingRuntimeDlls` 和 `presenterDiagnostic`，并提供 `events`、`primaryId`、`primary` 及可选音频计数。

`LiveSettingsPatch` 支持运行期间调整 `scaling`、`touchMode`、`fastForwardMode` 和 `frameRateCap`。帧率控制取决于计划中的控制文件，界面应检查 `updateLiveSettings` 返回的 `Result`。用户退出时调用 `handle.stop()`。通过 `rt.migrateLegacyProfile(json)` 迁移旧版配置，管理器释放运行时实例时调用 `rt.close()`。

**Prefix 管理。** `rt.prefixes.listPrefixes()` 返回各 prefix 的标识、初始化状态和大小。`getPrefix(id)` 查看单项，`discoverSaveDirs(id)` 返回可供备份的存档目录，`listLogDirs()` 枚举日志。游戏退出并备份存档后，`resetPrefix(id).getOrThrow()` 清空内容并保留空目录供下次启动初始化。`deletePrefix(id).getOrThrow()` 删除整个目录。这些方法均属于 `rt.prefixes`。

**Flutter 应用。** `bindings/flutter/umeshu` 提供 Dart 包 `umeshu`，Android 端调用上述单一全量 AAR，iOS 端的所有方法报告 `unsupported`。宿主应用的 Android 配置与本节相同。插件在附加到 Flutter 引擎时以 `UmeshuRuntimeConfig.forRoot` 配置运行时，根目录默认为 `filesDir/umeshu`，可由应用的 `io.umeshu.flutter.RUNTIME_ROOT` 元数据修改。`Umeshu.instance.launch` 以 `startActivityForResult` 打开 AAR 中的 `UmeshuGameActivity`，游戏结束后返回会话结果。`events` 流提供生命周期、帧统计和退出事件；`UmeshuSessionResult` 与 `UmeshuLifecycleEvent` 均提供可选 `diagnostics` 字段承载结构化诊断。插件从 `mavenLocal()` 或环境变量 `UMESHU_MAVEN_REPO` 指定的目录解析 `io.umeshu:umeshu-runtime`。用法与生成代码的方法见该目录的 README。

**React Native 应用（Nitro Modules）。** `bindings/react-native/umeshu` 提供基于 `react-native-nitro-modules` 与 `nitrogen` 的包 `react-native-umeshu`，API 与错误码同 Flutter 绑定保持一致。Android 端通过 `HybridUmeshuHost` 调用单一全量 AAR 并打开 `UmeshuGameActivity`，运行时根目录默认 `filesDir/umeshu`（可通过 `io.umeshu.rn.RUNTIME_ROOT` 元数据覆盖），通过 `addEventListener` 订阅会话事件，`UmeshuSessionResult` 与 `UmeshuLifecycleEvent` 携带可选 `diagnostics`；iOS 端保留相同 TypeScript 接口并报告 `unsupported`。依赖与生成步骤见 `bindings/react-native/umeshu/README.md`（使用 `pnpm` 管理）。

**Go / MyGo 应用。** `bindings/mygo/umeshu` 提供零 CGO、零外部 Go 依赖的 Go 模块（同时适配 [`egoist/mygo`](https://github.com/egoist/mygo) 桌面与移动端）：macOS Apple Silicon 端通过常驻 `umeshu-backend serve` NDJSON RPC 与 `prepare` / `launch` 子进程监管会话；Android 端随包携带 `mygo-plugin.json` 与 `android/UmeshuPlugin.kt`（通过 `mygo.Native(umeshu.PluginID)` 接入 `io.umeshu:umeshu-runtime` AAR）；`Error`、`SessionResult`、`SessionEvent` 及 JS 侧 `@umeshu/mygo` 均透传可选 `diagnostics` 结构化诊断；MyGo Web 前端可通过 `mygo.Bind(umeshu.NewService(client))` 或 `mygo.Use(mygo.Plugin{Name: umeshu.PluginID, Service: ...})` 配合 `bindings/mygo/umeshu/js`（`@umeshu/mygo`）调用。详情见 `bindings/mygo/umeshu/README.md`。

## 2. Android 独立插件 APK 接入（第三方多后端游戏管理器）

安装 `:plugin-android` 生成的 `io.umeshu.plugin`。调试 APK 可用于开发，发行用的 `plugin-android-release-unsigned.apk` 须先签名。管理器在自己的清单中声明服务查询，使包可见性过滤允许它发现兼容后端。

```xml
<queries>
    <intent>
        <action android:name="io.umeshu.action.BACKEND_PLUGIN" />
    </intent>
</queries>
```

以下代码从所有候选服务中选出 Umeshu。元数据属于服务，查询时须带 `GET_META_DATA`。管理器可用相同的查询结果呈现其他后端。

```kotlin
val action = "io.umeshu.action.BACKEND_PLUGIN"
val pm = context.packageManager
val service = pm.queryIntentServices(
    Intent(action), PackageManager.ResolveInfoFlags.of(PackageManager.GET_META_DATA.toLong())
).map { it.serviceInfo }.firstOrNull { s ->
    val meta = s.metaData
    s.packageName == "io.umeshu.plugin" &&
        meta?.getString("io.umeshu.plugin.backend_id") == "umeshu" &&
        meta.getInt("io.umeshu.plugin.protocol_version") == 1
} ?: return // 交由管理器显示其他可用后端。
val displayName = service.metaData.getString("io.umeshu.plugin.display_name") // Umeshu
val guestArchs = service.metaData.getString("io.umeshu.plugin.guest_archs")   // x86,x64
val bindIntent = Intent(action).setComponent(ComponentName(service.packageName, service.name))
```

接口定义位于 `platforms/android/umeshu/src/main/aidl/io/umeshu/runtime/plugin/`。仅调用独立插件的管理器可将这两个 AIDL 文件放入自己模块的同名包，并启用 `android.buildFeatures.aidl = true`。两个接口 `IUmeshuBackendService` 和 `IUmeshuBackendCallback` 均属于 `io.umeshu.runtime.plugin` 包。管理器用显式组件绑定选定服务。在 `ServiceConnection` 中将 Binder 转为接口，核验版本后注册管理器实现的 `IUmeshuBackendCallback.Stub`。回调的 `onLifecycleEvent(sessionId, stateJson)`、`onFrameStats(sessionId, snapshotJson)`、`onExit(sessionId, exitJson)` 分别用于会话状态、帧统计和退出报告。更新界面时切换到主线程。

```kotlin
// callback 是管理器持有的 IUmeshuBackendCallback.Stub 实例。
var backend: IUmeshuBackendService? = null
val connection = object : ServiceConnection {
    override fun onServiceConnected(name: ComponentName, binder: IBinder) {
        val candidate = IUmeshuBackendService.Stub.asInterface(binder)
        if (candidate.getProtocolVersion() == 1) {
            candidate.registerCallback(callback)
            backend = candidate
        }
    }
    override fun onServiceDisconnected(name: ComponentName) { backend = null }
}
val bound = context.bindService(bindIntent, connection, Context.BIND_AUTO_CREATE)
// 在管理器解除绑定时调用 backend?.unregisterCallback(callback)，
// 对返回 true 的绑定调用 context.unbindService(connection)。
```

`getProtocolVersion()` 返回整数。带 `Json` 后缀的方法返回 JSON 字符串，成功响应形如 `{"ok": ...}`，错误响应形如 `{"error":{"code":"...","message":"...","diagnostics":{...}}}`（`diagnostics` 为可选结构化诊断对象）。`getActiveSessionJson()` 存在活跃会话且有诊断快照时同样附带 `diagnostics` 字段。管理器先检查 `error`，再按方法读取 `ok` 的值。Binder 连接中断通过 Android 的 `RemoteException` 等机制报告。识别、组件安装等同步调用应在后台线程执行。

| 操作 | 服务方法 |
| --- | --- |
| 识别后端、组件状态及设置项 | `getBackendInfoJson()`、`getDeviceCapsJson()`、`getSettingsSchemaJson()` |
| 生成计划 | `detectGameJson(gameDirPath)`、`planLaunchJson(factsJson, settingsJson, overridesJson)`、`validatePlanJson(planJson)` |
| 管理 prefix | `listPrefixesJson()`、`deletePrefixJson(prefixId)`、`resetPrefixJson(prefixId)` |
| 安装组件 | `installComponentFromFileJson(componentKind, sourcePath, expectedSha256, version)`、`installComponentFromZipJson(componentKind, zipPath, expectedSha256, version)` |
| 移除组件 | `removeComponentJson(componentKind)` |
| 控制会话 | `getActiveSessionJson()`、`updateLiveSettingsJson(sessionId, patchJson)`、`stopSessionJson(sessionId)` |
| 订阅事件 | `registerCallback(cb)`、`unregisterCallback(cb)` |

组件接口接受的可覆盖 `componentKind` 标识为 `wine-pe`、`fex-wow64`、`fex-arm64ec`、`dxvk-x86`、`dxvk-x86-native`、`dxvk-x64`、`dxvk-arm64ec`、`cnc-ddraw`、`turnip` 和 `midi-soundfont`；随 APK 打包的 `wine-unix` 与 `vk-loader` 不允许通过接口替换或移除（返回 `unsupported` 错误）。

**从服务切换到游戏窗口。** 插件在自己的清单中导出 AAR 提供的游戏 Activity，供第三方管理器通过 `io.umeshu.action.LAUNCH_GAME` 启动。启动前的修改使用声明式 `LaunchOverrides`。例如，`{"schema_version":1,"prefix_id":"novel-jp","scaling":"fit","frame_rate_cap":60}` 指定 prefix、缩放与初始帧率。`extra_args` 是参数数组，`env_overrides` 与 `dll_overrides` 是字符串映射。下例在规划阶段应用修改，将最终计划交给 Activity，避免重复追加参数。示例中的 `launcher` 使用 `ActivityResultContracts.StartActivityForResult()` 注册。

```kotlin
fun payload(raw: String): Any {
    val reply = JSONObject(raw)
    reply.optJSONObject("error")?.let { error("${it.getString("code")}: ${it.getString("message")}") }
    return reply.get("ok")
}

// 后台线程，gameDir 是插件能读取的游戏目录。
val facts = payload(api.detectGameJson(gameDir.absolutePath)).toString()
val overrides = """{"schema_version":1,"prefix_id":"novel-jp","scaling":"fit"}"""
val plan = payload(api.planLaunchJson(facts, "{}", overrides)).toString()
payload(api.validatePlanJson(plan))

// 回到 Activity 主线程后启动，并保留 sessionId 供后续控制使用。
val sessionId = UUID.randomUUID().toString()
val launch = Intent("io.umeshu.action.LAUNCH_GAME").setPackage(service.packageName)
    .putExtra("io.umeshu.extra.TITLE", gameDir.name)
    .putExtra("io.umeshu.extra.GAME_DIR", gameDir.absolutePath)
    .putExtra("io.umeshu.extra.LAUNCH_PLAN_JSON", plan)
    .putExtra("io.umeshu.extra.SESSION_ID", sessionId)
    .putExtra("io.umeshu.extra.SHOW_OVERLAY", true)
launcher.launch(launch)
```

也可交由 Activity 规划，此时传入游戏目录，以字符串 `io.umeshu.extra.SETTINGS_JSON` 和 `io.umeshu.extra.OVERRIDES_JSON` 提供设置与声明式修改，省略 `io.umeshu.extra.LAUNCH_PLAN_JSON`。运行期间向同一个 `sessionId` 调用 `updateLiveSettingsJson(sessionId, """{"frame_rate_cap":45,"scaling":"integer"}""")`。帧率值为 0 时解除限制，指定上限时可取 15 至 120。缩放支持 `fit`、`integer`、`stretch` 和 `fill`。管理器可用 `stopSessionJson(sessionId)` 请求结束，读取 Activity 结果中的以下字段。

| 结果 extra | 用途 |
| --- | --- |
| `io.umeshu.extra.RESULT_EXIT_CODE` | 整数，缺少退出码时为 `-1` |
| `io.umeshu.extra.RESULT_ABNORMAL` | 布尔值，标记异常结束 |
| `io.umeshu.extra.RESULT_LOG_DIR` | 字符串，记录日志目录，可能为空 |
| `io.umeshu.extra.RESULT_SUMMARY` | 字符串，供界面展示会话摘要 |
| `io.umeshu.extra.RESULT_DIAGNOSTICS` | 可选 JSON 字符串，保存结构化诊断 |

Activity 完成时，结果 Intent 同时带有 `io.umeshu.extra.SESSION_ID` 与 `io.umeshu.extra.TITLE`。管理器可用该标识将 Activity 结果与 `onExit` 回调归入同一会话，并在收到任一退出报告时更新界面。

**存储边界。** `GAME_DIR`、组件文件与 ZIP 参数均为插件进程能读取的文件系统名称。管理器应使用双方均获准访问的游戏目录，或经导入将游戏放入插件可访问的位置。管理器自己的私有目录以及仅向管理器授权的 SAF URI 均只在管理器的访问范围内。prefix 保留在插件私有 `filesDir` 下，以支持 Wine 使用的 POSIX 符号链接。管理器通过服务操作 prefix。读取结果中标识的日志仍需相应的文件访问权限。

## 3. 桌面端后端插件接入（LunaBox 桌面端 · macOS Apple Silicon）

### 嵌入框架与独立播放器

`platforms/macos/umeshu/` 提供两种接入方式，分别对应 `platforms/android/umeshu/` 的嵌入式 AAR 和基于该模块构建的独立插件 APK。解压桌面归档后，从 `manifest.json` 读取相对于归档根目录的 `framework`、`player_app`、`backend` 和 `runtime`。

**嵌入模式。** 将 `frameworks/UmeshuRuntime.framework` 连同同目录的 `libumeshu_host.dylib` 和 `libumeshu_display.dylib` 嵌入管理器的 `Contents/Frameworks/`，保留框架内部的符号链接。通过 `umeshu_macos.h` 的 C ABI 调用 `umeshu_macos_host_new` 创建宿主，在主线程调用 `umeshu_macos_host_create_view` 创建 `UmeshuMetalView` 并加入窗口。支持运行期调节去抖动（`umeshu_macos_host_set_dedither_enabled`）、复古显示风格（`umeshu_macos_host_set_display_style`）、跨线程同步释放按住按键与快进（`umeshu_macos_host_release_held_inputs`）、查询当前代号（`umeshu_macos_host_get_generation`）、按需零常驻开销截取合成画面含弹窗（`umeshu_macos_host_capture_rgba` / `umeshu_macos_host_capture_png`）以及可选人工输入观测（`umeshu_macos_host_set_input_callback`）。通过 `umeshu_macos_host_start_socket` 在私有目录监听并通过后端 `env_overrides` 传入 `UMESHU_MACOS_PRESENT=host` 与 `UMESHU_HOST_SOCKET` 即可将 Wine 画面与输入接入宿主视图（协商可选 `UMESHU_FEATURE_FRAME_RELEASE` 逐帧释放确认）；不设或设为 `UMESHU_MACOS_PRESENT=wine` 时回退传统 Wine 自管窗口。结束会话时先停止外部调用，再在主线程调用 `umeshu_macos_host_free`。

**下载与解压。** 在 `SHA256SUMS.txt` 中查找 `umeshu-desktop-macos-arm64-<tag>` 对应的完整文件名并校验摘要。默认的 `.tar.xz` 和旧版 `.tar.gz` 均可用 Finder 或 `/usr/bin/tar -xf 文件名` 解压。手动发布的 `.tar.zst` 需要安装 Zstandard，使用 `zstd -dc --long=27 文件名 | /usr/bin/tar -xf -`。保留解压后的目录结构与符号链接。

**独立播放器。** 用户可从 Finder 打开 `UmeshuPlayer.app`。管理器可启动 `UmeshuPlayer.app/Contents/MacOS/umeshu-player`，通过 `--help` 查看参数。播放器默认采用 `--presentation host`，通过 `--presentation wine` 启用原生 Wine 窗口。宿主模式优先采用随包 WineMetalGL，支持运行期间首次请求 WGL 的游戏。管理器可在游戏的 `env_overrides` 中设置 `UMESHU_MACOS_OPENGL` 为 `apple` 或 `winemetalgl` 选择实现。宿主截图和输入控制保持可用。显式启用 Wine 窗口时，这两项操作报告 `blocked`。

使用 `--automation DIR` 启用文件控制。取得参与者授权后，另传 `--record-inputs DIR/inputs.ndjson` 录制人工输入。参见[播放器说明](../../platforms/macos/README.md)与[场景验证](../../tools/scenarios/README.md)。

两种模式共用 `umeshu-host` 与 `umeshu-display`。macOS 原生合成器通过 `IOSurface` 共享图像，使用 Metal 处理图像并在 `CALayer` 中呈现。Android 在 `SurfaceView` 中通过 `ASurfaceControl` 提交 `AHardwareBuffer`。

### 从源码构建发布包与签名要求

在 Apple Silicon Mac 上使用 `brew install vulkan-headers` 安装 Vulkan 头文件（如需本地编译 FEX 另需 `cmake`、`ninja` 与 `LLVM_MINGW`），然后从仓库根目录执行以下命令。打包前将表中的其余运行时组件放入 `target/macos-runtime/`。发布时传入与 Android 共用的基础前缀归档。开发构建可省略 `--prefix-template`，首次创建前缀时，后端将为随包 Wine 静默生成本机模板。

构建 DXMT 需要 Meson、Ninja、Apple Metal 编译工具、Bison 3、LLVM 15 静态库及支持 ARM64EC 的 LLVM-MinGW。设置 `LLVM_MINGW` 和 `DXMT_LLVM_PATH` 指向相应工具的安装目录。使用解压到自定义目录的 Homebrew LLVM 15 时，还需将 `DXMT_ZSTD_STATIC` 设为 `libzstd.a` 的完整文件名。请先构建 macOS Wine。构建程序会从相同的 Wine 源码编译 WineMetal 所需的导入库。

```sh
cargo build --release --locked -p umeshu-cli --bin umeshu-backend
python3 tools/build_macos.py display-layer
python3 tools/build_macos.py fex        # 交叉构建 FEX WoW64 / ARM64EC PE DLL
python3 tools/build_macos.py dxmt-native
python3 tools/build_macos.py dxmt --arch all
python3 tools/build_macos.py framework
python3 tools/build_macos.py player-app
python3 tools/build_macos.py bundle \
  --prefix-template target/prefix-template/prefix-template.tar.xz \
  --framework target/macos-runtime/UmeshuRuntime.framework \
  --player-app target/macos-runtime/UmeshuPlayer.app
```

`framework` 和 `player-app` 默认将构建结果复制到 `target/macos-runtime/`，可通过 `--out-dir` 指定其他目录。`bundle` 默认要求包含 FFmpeg 的 Wine、FEX 和完整 DXMT。开发期间可分别用 `REQUIRE_FFMPEG=0`、`REQUIRE_FEX=0`、`REQUIRE_DXMT=0` 放宽对应组件的检查。打包结果位于 `target/macos-build/umeshu-desktop-macos-arm64/`。省略任一产品参数时，打包程序在 `target/macos-platform/` 中查找相应产品，找到后才添加对应的清单字段。发布 CI 显式指定两项，并将后端与 `runtime/display/` 一同打包。

> **Apple Silicon 地址布局。** 普通签名的 macOS 运行包保留 `runtime/wine/.umeshu-guest-relocated`，由后端选择重定位共享页与 WoW64 客体窗口。请使用随包后端启动。所有签名方式均使用原生 16 KiB 宿主页，Windows 客体页为 4 KiB。固定共享页要求正式 `CODESIGN_IDENTITY` 和包含 `com.apple.developer.cross-architecture-support` 的 `PROVISIONING_PROFILE`。临时签名构建关闭 Hardened Runtime。

### 运行时与后端检查

清单中的 `components` 仅列出 `runtime/` 下的组件。分发完整运行时前，核对清单是否包含目标所需的随包组件。

管理器通过环境变量 `UMESHU_RUNTIME_DIR` 指定自包含运行时的根目录，命令行参数 `--runtime-dir` 优先。省略两项时，后端相对于可执行文件所在目录依次查找 `../runtime/` 和 `runtime/`。`serve`、`prepare` 和 `launch` 进程应使用同一份运行时。游戏的可写 prefix 由 `--prefix-root` 单独指定。

| 根目录下的子目录 | 随包组件与用途 |
| --- | --- |
| `wine/` | 原生 ARM64 Wine 的 `bin/wine`、`bin/wineserver` 和配套库，支持 `UMESHU_MACOS_PRESENT=host` 宿主呈现与传统 `winemac.drv` 窗口，使用 `winecoreaudio.drv` 输出音频 |
| `fex/` | WoW64 使用 `libwow64fex.dll` 执行 x86 代码，ARM64EC 使用 `libarm64ecfex.dll` 执行 x64 代码 |
| `dxmt/` | x86 优先使用 `x32-native/` 代理、`dxmt_native.so` 和六个 ARM64 动态库，另有 `x32/` 作为备选。x64 优先使用 `arm64ec/`，其次使用 `x64/`。三个 PE 目录的内置 `winemetal.dll` 共用 `winemetal.so`。清单含 `dxmt-airconv` 时，`winemetal.so` 和原生入口 `winemetal.dylib` 共同依赖同目录的 `libdxmt_airconv.dylib` |
| `dxvk/` | `x32/` 供 x86 游戏使用，`arm64ec/` 供 x64 游戏使用。核心包含 `d3d9.dll`、`d3d11.dll` 和 `dxgi.dll`，并按需探测可选 `d3d8.dll`、`d3d10.dll`、`d3d10_1.dll`、`d3d10core.dll` |
| `cnc-ddraw/` | `ddraw.dll` 为旧版 DirectDraw 游戏提供兼容支持 |
| `moltenvk/` | `MoltenVK_icd.json` 与 `libMoltenVK.dylib` 将 Vulkan 调用映射到 Metal |
| `display/` | `libumeshu_display.dylib` 提供帧规划。清单 `umeshu_display_layer.json` 指向 Vulkan Present Layer `libumeshu_display_vk_layer.dylib` |

**启动前检查。** 后端默认从 `wine/bin/` 查找 `wine` 或 `wine64` 以及 `wineserver`。管理器也可通过 `--wine` 和 `--wineserver` 指定包内的可执行文件。自包含运行时无需系统预装 Wine 或 Rosetta。先调用 `info` 核对 `backend_id`、`protocol_version`、`wine_binary` 和 `wineserver_binary`。`ready` 和 `missing_components` 仅反映 Wine 与 wineserver 的可用性。再查看 `caps` 的 `available_components` 字段，核对游戏位数对应的 FEX 和图形组件。DXMT 模式下，x86 应检查 `dxmt_x86_native` 或 `dxmt_x86`，x64 应检查 `dxmt_arm64ec` 或 `dxmt_x64`。用 `launch --dry-run` 检查 `stage_actions` 中实际选用的 DLL。使用 Vulkan 时，还应确认 `moltenvk` 和 `display_vk_layer` 均为 `true`。

检查 DXVK 启动计划的 `prepare --dry-run` 报告，确认 `VK_ICD_FILENAMES` 和 `VK_DRIVER_FILES` 指向包内的 `moltenvk/MoltenVK_icd.json`。启用静止帧跳过或 2 倍增量超分辨率处理时，`VK_LAYER_PATH` 应指向 `display/`，`VK_INSTANCE_LAYERS` 应包含 `VK_LAYER_UMESHU_display`。

**显示尺寸。** 播放器启动时把所在屏幕的像素尺寸和刷新率交给共享规划器。嵌入方可用 `umeshu_macos_resolve_display_plan` 计算宿主握手参数，并通过后端的 `--display-width`、`--display-height` 与 `--display-refresh-mhz` 传入同一屏幕数据。刷新率单位为毫赫兹。显式桌面设置 `virtual_desktop` 优先于屏幕尺寸。窗口大小使用 AppKit 点，鼠标事件随画面缩放映射到游戏客户区。

**运行时调整显示设置。** 在启动游戏前，将游戏进程的 `UMESHU_DISPLAY_CONFIG_FILE` 设为当前会话配置文件的绝对文件名。MoltenVK 上的 `VK_LAYER_UMESHU_display` 在获取交换链图像时检查该文件，每秒最多一次。文件每行包含一个设置，例如以下配置启用静止帧跳过、FSR1、去抖动与 CRT 风格：

```ini
dedup=true
upscaler=fsr1
damage_overlay=false
dedither=1
style=crt
```

游戏运行期间，将 `upscaler` 修改为 `anime4k_fast` 即可切换滤镜，`dedither` 支持 `0`/`1`，`style` 支持 `none`/`crt`/`lcd`/`warm_paper`，将 `damage_overlay` 设为 `true` 可标记画面变化区域。框架宿主也可通过 `umeshu_macos_write_display_config` 或扩展接口 `umeshu_macos_write_display_config_ex` 更新该文件。

### 会话故障与停止

管理器应先检查 `abnormal` 与停止请求，再从 `diagnostics.events` 查找 `id` 等于 `primary_id` 的事件。`primary_id: null` 表示宿主未确定主因。界面可显示会话 `summary`，保留其余事件供排查。显式停止后，清理失败或报告保存失败仍可能使会话异常结束。

| 字段 | 解释 |
| --- | --- |
| `schema_version`、`coverage`、`dropped_count` | 诊断格式版本、覆盖程度及接收端统计的丢弃数。当前覆盖为 `partial` |
| `code`、`source`、`phase`、`severity` | 事件分类、来源、阶段与严重性 |
| `native_code.domain`、`native_code.value` | 保留错误码所属系统与原始值。Windows 进程的 `process_exited.exit_code` 保留完整 32 位，宿主退出码另行记录 |
| `evidence`、`recovered` | `producer` 来自游戏运行组件，`host` 来自宿主。处理成功的回退可带有 `recovered=true` |
| `process_sequence`、`guest_pid`、`parent_guest_pid` | 同一次创建的 Windows 进程及父进程关系，可用于检查程序交接 |
| `stopped`、`handed_off` | 分别表示请求停止与启动器向后续进程移交控制权 |
| `private_server_stopped`、`report_saved` | 仅 `true` 确认相应操作成功，缺失表示缺少证据 |

Android Activity 结果通过 `diagnostics` 提供停止和清理信息。桌面 `exited` 在顶层提供这些字段。启动准备之前的故障可能只有 `error.diagnostics`。管理器应保留原有错误码及文本，兼容缺少诊断的旧版本，并允许新增字段。可用 `session_id` 和事件 `id` 合并实时与终态观测。

启用 `launch --diagnostic-events` 后，桌面后端通过 stdout 发送 `diagnostic`。显式设置 `UMESHU_AUDIO_METRICS=1` 时，可额外收到 `audio_metrics`。可选的 `audio_samples` 与 `audio_underruns` 分别表示非静音声道样本数及播放缓冲供应不足次数。缺少测量数据时省略相应字段。

本机详细报告可能含有完整启动设置和日志。桌面通过 `exited.report` 定位报告，Android 嵌入方可从运行时 `reportsDir` 查找 `game-<会话日志目录名>.json`。提供给其他人的故障摘要宜选取会话标识、事件来源、主因、原始错误码与清理状态。自动化报告按字段白名单导出。

### 后端命令、结构化诊断与会话控制

CLI 调用出错时在 stderr 输出 JSON 错误（`{"error":{"code":"usage_error"|"runtime_error","message":"...","diagnostics":{...}}}`），退出码 `2` 表示参数错误、`1` 表示运行时错误。`serve` 的错误响应同样保留既有 `code`/`message` 并附带 `diagnostics`。

| CLI 命令与必需参数 | 输出与用途 |
| --- | --- |
| `info`、`caps`、`schema` | 后端身份与就绪状态、设备能力、设置字段定义 |
| `detect DIR` | 游戏特征 JSON，目录是位置参数 |
| `plan --game-dir DIR` | 输出计划。可提供 `--facts-file`、`--caps-file`、`--overrides-file`、`--runtime-dir`。设置使用 `--settings-file` 或 `--settings-json` |
| `validate --plan-file FILE` | 验证成功返回 `{"valid":true}` |
| `prepare --game-dir DIR --prefix-root ROOT --plan-file FILE` | 准备 prefix。`--dry-run` 输出准备报告 |
| `launch --game-dir DIR --prefix-root ROOT` | 默认自行规划并准备。可传 `--plan-file FILE` 复用计划，或提供规划输入。两种方式都可附加 `--overrides-file`。另支持 `--log-dir`、`--skip-prepare`、`--dry-run` 与 `--diagnostic-events`（实时输出 `diagnostic` 事件及 `preparing.diagnostic_socket`）；终态 `exited` 事件与 `session-report.json` 均附带结构化 `diagnostics`、`summary`、`private_server_stopped` 与 `report_saved` |
| `prefix list --prefix-root ROOT` | 枚举游戏 prefix |
| `prefix info`、`prefix saves`、`prefix reset`、`prefix delete` | 每项都需要 `--prefix-root ROOT --id ID`，分别查询详情、发现存档目录、重置和删除 |
| `serve` | 常驻逐行请求服务，可用 `--prefix-root ROOT` 设置默认目录 |

**运行时帧率。** 在 `preparing` 事件中读取 `live_controls.supports_live_fps` 和 `initial_target_fps`。前者为真时可向本次启动的标准输入发送 `{"cmd":"set_fps","fps":45}`，以 `fps_updated` 返回的数值更新界面。零表示取消限帧，正数范围为 15 到 120。能力字段缺失时保留启动设置。macOS 的 DXMT 宿主呈现和 Android 的 Turnip 呈现共用帧率调度代码。

**Go 启动示例。** 以下函数演示一次会话控制检查。它在 `launched` 后请求 45 FPS，收到确认或控制错误后发送停止指令。游戏管理界面可在相应的用户操作时发送这两条消息。stdout 仅用于解析事件，stderr 保留给后端诊断。读取到 EOF 后还须等待进程，启动早期的错误可能仅通过 stderr 和进程退出状态报告。

```go
package backend

import (
    "context"
    "encoding/json"
    "errors"
    "fmt"
    "io"
    "os"
    "os/exec"
    "strings"
)

func CheckSession(ctx context.Context, bin, gameDir, prefixRoot, planFile string) error {
    ctx, cancel := context.WithCancel(ctx)
    defer cancel()
    cmd := exec.CommandContext(ctx, bin, "launch", "--game-dir", gameDir,
        "--prefix-root", prefixRoot, "--plan-file", planFile)
    cmd.Stderr = os.Stderr
    in, err := cmd.StdinPipe()
    if err != nil { return err }
    defer in.Close()
    out, err := cmd.StdoutPipe()
    if err != nil { return err }
    if err := cmd.Start(); err != nil { return err }

    decoder := json.NewDecoder(out)
    var protocolErr error
    var exited bool
    for {
        var event struct {
            Event, Report, Message string
            LogDir string `json:"log_dir"`
            PID int `json:"pid"`
            ExitCode *int `json:"exit_code"`
            Abnormal bool
        }
        err = decoder.Decode(&event)
        if errors.Is(err, io.EOF) { break }
        if err != nil { protocolErr = err; break }
        switch event.Event {
        case "preparing":
            fmt.Println("日志目录", event.LogDir)
        case "launched":
            fmt.Println("Wine PID", event.PID)
            _, err = fmt.Fprintln(in, `{"cmd":"set_fps","fps":45}`)
        case "fps_updated", "control_error":
            if event.Event == "control_error" { protocolErr = errors.New(event.Message) }
            _, err = fmt.Fprintln(in, `{"cmd":"stop"}`)
        case "exited":
            exited = true
            fmt.Println("会话报告", event.Report, "异常退出", event.Abnormal)
            if event.ExitCode != nil { fmt.Println("退出码", *event.ExitCode) }
        }
        if err != nil { protocolErr = err; break }
    }
    if err != nil && !errors.Is(err, io.EOF) { cancel() }
    if waitErr := cmd.Wait(); waitErr != nil { return errors.Join(protocolErr, waitErr) }
    if protocolErr != nil { return protocolErr }
    if !exited { return errors.New("会话缺少 exited 事件") }
    return nil
}
```

**Go 查询示例。** `serve` 使用 Umeshu 的 JSON-RPC 消息格式，通过 NDJSON 传输。每行包含 `id`、`method` 和可选的对象 `params`，响应携带同一 `id` 和 `ok` 或 `error`。以下函数与前例共用包和导入，发送一次查询后通过 stdin 的 EOF 结束服务。常驻客户端保留 stdin，每次发送一行并按 `id` 匹配响应。

```go
func QueryCaps(ctx context.Context, bin string) (json.RawMessage, error) {
    cmd := exec.CommandContext(ctx, bin, "serve")
    cmd.Stdin = strings.NewReader(`{"id":1,"method":"caps","params":{}}` + "\n")
    cmd.Stderr = os.Stderr
    data, err := cmd.Output()
    if err != nil { return nil, err }
    var reply struct {
        ID int
        OK json.RawMessage
        Error *struct{ Code, Message string }
    }
    if err := json.Unmarshal(data, &reply); err != nil { return nil, err }
    if reply.ID != 1 { return nil, fmt.Errorf("响应 ID %d", reply.ID) }
    if reply.Error != nil { return nil, fmt.Errorf("%s: %s", reply.Error.Code, reply.Error.Message) }
    return reply.OK, nil
}
```

`serve` 接受 `info`、`caps`、`schema`、`detect`、`plan`、`validate`、`prefix.list`、`prefix.info`、`prefix.saves`、`prefix.reset`、`prefix.delete` 和 `live.set_fps`。`detect` 使用 `params.game_dir`。`plan` 可接收 `game_dir`、`facts`、`settings`、`caps`、`overrides` 对象（或对应 `*_file` 路径）。`prefix.*` 单项操作接受 `id` 或 `prefix_id`。`validate` 和 `live.set_fps` 接受 `plan` 或 `plan_file`。后者还需要 `fps` 以及请求中或服务启动时指定的 `prefix_root`；仅当计划中的 `live_controls.supports_live_fps` 为 `true` 时生效（macOS 默认通过 `dxvk.conf` 在启动时设置帧率上限，运行期间的调节请求会返回 `control_error` 或 `request_error`）。准备和启动游戏分别创建 `prepare` 和 `launch` 子进程。停止指令发给所属 `launch` 进程的 stdin。
