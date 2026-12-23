# Umeshu React Native 绑定（Nitro Modules）

基于 [`react-native-nitro-modules`](https://nitro.margelo.com/) 与 `nitrogen` 实现的 React Native 绑定（包名 `react-native-umeshu`），与 [Flutter 插件](../../flutter/umeshu/README.md) 保持一致的 API 表面与错误码。

Android 端通过 Nitrogen 生成的 JSI/fbjni 桥接调用单一全量运行时 AAR（`io.umeshu:umeshu-runtime`），并在全屏 `UmeshuGameActivity` 中运行游戏；iOS 端保留相同的 TypeScript 接口，`isSupported()` 返回 `false`，其余调用抛出 `UmeshuError('unsupported', ...)`。

## Android 宿主配置

宿主应用需要 Android 13（API 33）及以上、`arm64-v8a` ABI、Java 17，以及 React Native 宿主已安装 `react-native-nitro-modules`（`^0.37.0`）。

在宿主 `android/app/build.gradle`（或 `build.gradle.kts`）中确保开启原生库提取并仅打包 `arm64-v8a`：

```gradle
android {
    defaultConfig {
        minSdkVersion 33
        ndk {
            abiFilters "arm64-v8a"
        }
    }
    packagingOptions {
        jniLibs {
            useLegacyPackaging true
        }
    }
    aaptOptions {
        noCompress "zst"
    }
}
```

在宿主 `AndroidManifest.xml` 的 `<application>` 上添加 `android:extractNativeLibs="true"`。默认运行时数据根目录为 `filesDir/umeshu`，如需自定义子目录，在 `<application>` 内添加：

```xml
<meta-data android:name="io.umeshu.rn.RUNTIME_ROOT" android:value="game-runtime" />
```

## 获取 Android 运行时 AAR

与 Flutter 插件一致，本模块从 `mavenLocal()` 或环境变量 `UMESHU_MAVEN_REPO` 解析 `io.umeshu:umeshu-runtime`（默认版本 `0.1.0`，可通过 `UMESHU_VERSION` 或仓库中的 `maven-metadata.xml` 覆盖）：

```sh
export UMESHU_MAVEN_REPO=/absolute/directory/umeshu-maven-repo
```

本地构建发布到本地 Maven 仓库：

```sh
cd platforms/android
./gradlew :umeshu:publishToMavenLocal
```

并确保宿主工程的 Gradle 仓库配置包含 `mavenLocal()`（及可选的 `UMESHU_MAVEN_REPO`）。

## 安装与使用

在 React Native 宿主中以本地路径依赖本模块并安装 peer dependency：

```json
{
  "dependencies": {
    "react-native-nitro-modules": "^0.37.2",
    "react-native-umeshu": "file:../umeshu/bindings/react-native/umeshu"
  }
}
```

使用示例：

```ts
import { Umeshu, UmeshuError } from 'react-native-umeshu'

export async function play(title: string, gameDir: string): Promise<string> {
  const runtime = Umeshu.instance
  if (!(await runtime.isSupported())) return '此设备尚未支持'

  const facts = await runtime.detect(gameDir)
  const info = await runtime.backendInfo()
  const missing = facts.arch === 'x86' ? info.missingForX86 : info.missingForX64
  if (missing.length > 0) return `缺少组件 ${missing.join(', ')}`

  const planJson = await runtime.plan({ factsJson: facts.rawJson })
  await runtime.validatePlan(planJson)

  const unsubscribe = runtime.addEventListener((event) => {
    if (event.type === 'lifecycle') {
      console.log('lifecycle:', event.sessionId, event.state, event.winePid)
    } else if (event.type === 'frame') {
      console.log('frame:', event.frame, event.width, event.height)
    }
  })

  try {
    const result = await runtime.launch({ title, gameDir, planJson })
    return result.summary
  } catch (err) {
    if (err instanceof UmeshuError) {
      throw new Error(`[${err.code}] ${err.message}`)
    }
    throw err
  } finally {
    unsubscribe()
  }
}
```

运行期间可通过事件中的 `sessionId` 调用 `runtime.updateLiveSettings(sessionId, { frameRateCap: 45, scaling: 'integer' })` 或 `runtime.stop(sessionId)`。

## 开发验证

修改 `src/specs/UmeshuHost.nitro.ts` 后，在本目录执行：

```sh
pnpm install
pnpm run specs
pnpm run typecheck
pnpm run build
pnpm test
```
