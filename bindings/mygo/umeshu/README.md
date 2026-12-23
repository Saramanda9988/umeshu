# Umeshu Go / MyGo 绑定

面向纯 Go 应用以及 [`egoist/mygo`](https://github.com/egoist/mygo) 桌面端与移动端应用的 Umeshu 绑定（Go 模块 `github.com/Saramanda9988/umeshu/bindings/mygo/umeshu`）。

核心 Go 包**零 CGO、零外部 Go 依赖**，一套 API 同时覆盖：

- **纯 Go / MyGo 桌面端（Linux / macOS）**：通过常驻 `umeshu-backend serve`（NDJSON RPC）与 `umeshu-backend prepare` / `launch` 子进程查询能力、规划、管理 prefix、监管会话并实时调整帧率与停止游戏。
- **MyGo 移动端（Android / iOS）**：包根目录自带 `mygo-plugin.json`、`android/UmeshuPlugin.kt`（对接 `io.umeshu:umeshu-runtime` AAR）与 `ios/UmeshuPlugin.swift`（`isSupported` 返回 `false`，其余调用返回 `unsupported`）。`mygo.Native(umeshu.PluginID)` 满足 `umeshu.NativeBridge` 结构接口，无需额外胶水层即可接入。
- **MyGo Web 前端**：`umeshu.NewService(client)` 可直接交给 `mygo.Bind(...)` 自动生成 TypeScript 客户端，或通过 `mygo.Use(mygo.Plugin{Name: umeshu.PluginID, Service: ...})` 搭配 [`js/`](js)（`@umeshu/mygo`）调用。

## 1. 纯 Go / MyGo 桌面端使用

先构建或下载 `umeshu-backend`（`cargo build --release -p umeshu-cli`），再在 Go 中创建客户端：

```go
package main

import (
	"context"
	"fmt"
	"log"

	"github.com/Saramanda9988/umeshu/bindings/mygo/umeshu"
)

func main() {
	ctx := context.Background()
	client := umeshu.New(umeshu.Options{
		BackendPath: "/path/to/umeshu-backend",
		PrefixRoot:  "/path/to/prefixes",
	})
	defer client.Close()

	info, err := client.BackendInfo(ctx)
	if err != nil {
		log.Fatal(err)
	}
	if !info.ReadyForArch("x86") {
		log.Fatalf("backend not ready, missing: %v", info.MissingForArch("x86"))
	}

	facts, err := client.Detect(ctx, "/games/vn")
	if err != nil {
		log.Fatal(err)
	}
	plan, err := client.Plan(ctx, umeshu.PlanRequest{FactsJSON: facts.Raw})
	if err != nil {
		log.Fatal(err)
	}

	sess, err := client.Launch(ctx, umeshu.LaunchRequest{
		Title:    "Sample VN",
		GameDir:  "/games/vn",
		PlanJSON: plan,
	})
	if err != nil {
		log.Fatal(err)
	}

	go func() {
		for ev := range sess.Events() {
			fmt.Printf("event: %s state=%s pid=%v\n", ev.Type, ev.State, ev.WinePID)
		}
	}()

	res, err := sess.Wait(ctx)
	if err != nil {
		log.Fatal(err)
	}
	fmt.Printf("exited: summary=%s abnormal=%v\n", res.Summary, res.Abnormal)
}
```

## 2. 在 MyGo 应用中使用（桌面 + Android）

### 统一初始化（桌面自动走 `umeshu-backend`，Android 自动走原生插件）

```go
package main

import (
	"github.com/egoist/mygo"
	"github.com/Saramanda9988/umeshu/bindings/mygo/umeshu"
)

func main() {
	client := umeshu.New(umeshu.Options{
		BackendPath: "/path/to/umeshu-backend", // 桌面端使用
		PrefixRoot:  "/path/to/prefixes",       // 桌面端使用
		Native:      mygo.Native(umeshu.PluginID), // Android / iOS 自动接管
	})
	defer client.Close()

	// 方式 A：直接 Bind，由 `mygo generate` 自动生成强类型 TS 客户端
	mygo.Bind(umeshu.NewService(client))

	// 方式 B：作为 MyGo Plugin 注册，前端通过 `@umeshu/mygo` 调用
	// mygo.Use(mygo.Plugin{
	//     Name:    umeshu.PluginID,
	//     Service: umeshu.NewService(client),
	// })

	// 如需向 Web 页面推送实时会话事件，可用 mygo.NewEvent 转发：
	// sessionEvents := mygo.NewEvent[umeshu.SessionEvent]("umeshu:event")
	// client.OnEvent(func(ev umeshu.SessionEvent) { sessionEvents.Emit(ev) })

	mygo.App.Run()
}
```

### MyGo Android 构建说明

导入本包后，`mygo build android` 会自动识别包目录中的 `mygo-plugin.json`，将 `android/UmeshuPlugin.kt` 编译进 `dev.mygo` 包并加入 `io.umeshu:umeshu-runtime:0.1.0` 依赖。宿主 Android 配置需满足与 Umeshu AAR 一致的运行要求：

- `minSdk >= 33`，仅打包 `arm64-v8a`
- `<application android:extractNativeLibs="true">`
- 将 `io.umeshu:umeshu-runtime` 发布到 `mavenLocal()`（`cd platforms/android && ./gradlew :umeshu:publishToMavenLocal`）或配置 `UMESHU_MAVEN_REPO` 对应仓库
- 如需自定义 Android 运行时子目录，可在 `<application>` 中添加 `<meta-data android:name="io.umeshu.mygo.RUNTIME_ROOT" android:value="game-runtime" />`

### MyGo Web 前端包（可选）

如果采用 `mygo.Use(mygo.Plugin{Name: umeshu.PluginID, Service: umeshu.NewService(client)})`，可在前端通过 `pnpm` 引用 `bindings/mygo/umeshu/js`（包名 `@umeshu/mygo`）：

```sh
cd bindings/mygo/umeshu/js
pnpm install
pnpm run typecheck
pnpm run build
```

## 开发验证

在 `bindings/mygo/umeshu` 目录运行 Go 单元测试：

```sh
go test -v ./...
```

若已构建桌面 `umeshu-backend` 二进制，可额外运行真实后端集成测试：

```sh
UMESHU_BACKEND=../../../target/debug/umeshu-backend go test -v ./...
```
