# Umeshu Go / MyGo 绑定

面向纯 Go 应用以及 [`egoist/mygo`](https://github.com/egoist/mygo) 桌面端与移动端应用的 Umeshu 绑定（Go 模块 `github.com/Saramanda9988/umeshu/bindings/mygo/umeshu`）。

核心 Go 包无需 CGO 和外部 Go 依赖，支持 macOS 和 Android。

**macOS 桌面端**面向 Apple Silicon。纯 Go 和 MyGo 应用通过常驻的 `umeshu-backend serve` 查询设备能力、生成启动方案并管理 Wine 前缀，使用 `prepare` 和 `launch` 子命令准备前缀并启动游戏。

**Android 移动端**通过 `android/UmeshuPlugin.kt` 调用 `io.umeshu:umeshu-runtime` AAR。`mygo.Native(umeshu.PluginID)` 实现了 `umeshu.NativeBridge` 接口。iOS 插件仅提供占位实现，`isSupported` 返回 `false`。

**MyGo Web 前端**可以通过 `mygo.Bind(umeshu.NewService(client))` 生成 TypeScript 客户端，也可以通过 `mygo.Use` 注册服务并搭配 [`@umeshu/mygo`](js) 调用。

## 1. 在 macOS 上使用 Go 和 MyGo

使用 `cargo build --release -p umeshu-cli` 构建 `umeshu-backend`，并准备配套的 ARM64 运行时目录。目录中的 `wine/bin` 提供 Wine 和 wineserver，`fex` 提供 WoW64 和 ARM64EC 翻译器。Vulkan 游戏使用 `moltenvk` 中的 MoltenVK 和 `display` 中的 `umeshu-display` Vulkan 呈现层。DXVK 优先使用 `dxvk/arm64ec` 中的 64 位 DLL，缺少该版本时使用 `dxvk/x64`。

示例通过 `Options.RuntimeDir` 指定运行时目录。省略该字段时，后端依次检查 `UMESHU_RUNTIME_DIR`、相对于后端可执行文件所在目录的 `../runtime` 和 `runtime`。后端仅使用随包提供或显式指定的 Wine 工具。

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
		RuntimeDir:  "/path/to/runtime",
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

## 2. 在 MyGo 应用中使用 macOS 和 Android 后端

### 初始化客户端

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
		Native:      mygo.Native(umeshu.PluginID), // Android 使用原生插件
	})
	defer client.Close()

	// 通过 Bind 注册服务，由 mygo generate 生成 TypeScript 客户端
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
