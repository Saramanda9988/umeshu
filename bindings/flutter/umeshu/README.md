# Umeshu Flutter 插件

> 最后更新：2027-01-01 15:06 +08:00

游戏管理器可通过 `package:umeshu/umeshu.dart` 识别 Windows 游戏、生成启动计划、管理组件和 Wine prefix，并在 Android 游戏窗口中运行游戏。会话事件通过广播流传递，`launch` 返回的 Future 在游戏窗口结束时完成。iOS 保留插件注册和相同的 Dart 接口，`isSupported()` 返回 `false`，其他宿主调用返回 `unsupported`。

## Android 宿主配置

宿主需要 Android 13 或以上版本、`arm64-v8a` ABI 和 Java 17。Wine 从应用安装目录加载原生库，因此 APK 构建和系统安装都要启用原生库提取。在宿主的 `android/app/build.gradle.kts` 中设置：

```kotlin
android {
    defaultConfig {
        minSdk = 33
        ndk {
            abiFilters.clear()
            abiFilters += "arm64-v8a"
        }
    }
    packaging.jniLibs.useLegacyPackaging = true
}
```

在宿主 `AndroidManifest.xml` 的 `application` 元素上设置 `android:extractNativeLibs="true"`。插件默认将运行时数据保存在 `filesDir/umeshu`。要指定其他子目录，在同一元素内添加：

```xml
<meta-data android:name="io.umeshu.flutter.RUNTIME_ROOT" android:value="game-runtime" />
```

## 获取 Android 运行时

插件仅依赖单一全量 AAR `io.umeshu:umeshu-runtime:0.1.0`（已内置 Rust/JNI、Wine Unix/PE、Turnip、FEX、DXVK、cnc-ddraw 与 MIDI 音色库，首次启动自动解压）。从 Release 下载并解压 `umeshu-maven-repo` 构建产物，把含有 `io/umeshu` 的目录指定为 Maven 仓库：

```sh
export UMESHU_MAVEN_REPO=/absolute/directory/umeshu-maven-repo
```

使用本地构建时，先准备原生库与 `target/runtime-bundle/`，再从仓库根目录运行：

```sh
cd platforms/android
./gradlew :umeshu:publishToMavenLocal
```

在宿主 Android 工程的依赖仓库配置中包含以下内容。示例应用在 `android/build.gradle.kts` 的 `allprojects.repositories` 中配置这些仓库。通过 `dependencyResolutionManagement` 管理仓库的宿主可将同样的配置放入设置文件。

```kotlin
repositories {
    mavenLocal()
    System.getenv("UMESHU_MAVEN_REPO")?.takeIf { it.isNotBlank() }?.let { repo ->
        maven { url = uri(repo) }
    }
    google()
    mavenCentral()
}
```

## 使用示例

将插件作为 Flutter 宿主的本地包依赖。以下示例假定宿主与 Umeshu 仓库位于同一父目录。

```yaml
dependencies:
  umeshu:
    path: ../umeshu/bindings/flutter/umeshu
```

`isSupported` 检查系统版本和 ABI。使用 `backendInfo` 查看当前游戏架构所需的组件。游戏目录须为 Android 宿主进程可读取的文件系统目录。

```dart
import 'package:umeshu/umeshu.dart';

Future<String> play(String title, String gameDir) async {
  final runtime = Umeshu.instance;
  if (!await runtime.isSupported()) return '此设备尚未支持';
  final facts = await runtime.detect(gameDir);
  final info = await runtime.backendInfo();
  final missing = facts.arch == 'x86' ? info.missingForX86 : info.missingForX64;
  if (missing.isNotEmpty) return '缺少组件 ${missing.join(", ")}';

  final plan = await runtime.plan(factsJson: facts.rawJson);
  await runtime.validatePlan(plan);
  final result = await runtime.launch(
    UmeshuLaunchRequest(title: title, gameDir: gameDir, planJson: plan),
  );
  return result.summary;
}
```

在启动前订阅 `Umeshu.instance.events`，通过事件的 `sessionId` 调用 `updateLiveSettings` 或 `stop`。订阅者可收到 `UmeshuLifecycleEvent`、`UmeshuFrameEvent` 和 `UmeshuExitEvent`。页面销毁时取消订阅。省略 `planJson` 时，游戏窗口会识别目录，并使用可选的 `settingsJson` 生成计划。要在启动时应用 `overridesJson`，应提供尚未应用这些修改的计划。

组件安装与移除使用 AAR 标识符：`wine-pe`、`fex-wow64`、`fex-arm64ec`、`dxvk-x86`、`dxvk-x86-native`、`dxvk-x64`、`dxvk-arm64ec`、`cnc-ddraw`、`turnip`、`midi-soundfont`。宿主可捕获 `UmeshuException`，根据 `code` 区分参数错误、文件缺失、会话结束、平台支持情况和内部错误。

## 开发验证

Pigeon 29.2.0 仅用于开发期间生成 Dart、Kotlin 和 Swift 通信代码。Dart 生成文件引用 `meta` 注解；Android 生成文件使用 Kotlin 协程在主线程收发消息。修改 `pigeons/umeshu_api.dart` 后，在本包目录执行：

```sh
flutter pub get
dart run pigeon --input pigeons/umeshu_api.dart
flutter analyze
flutter test
```

`example` 是可运行的 Android 示例。配置 Maven 仓库后，在该目录使用 `flutter run` 启动，输入游戏目录并点击 **Launch**。
