# Umeshu Agent 地图

先读 [README.md](README.md) 了解仓库结构，再读 [docs/design.md](docs/design.md) 中与任务相关的章节。

## 约束

- MUST 不修改上游源码本身：对 Wine、FEX、DXVK、cnc-ddraw、Mesa 的改动只以补丁形式放在 `upstream/<名称>/patches/`，并在 `upstream/versions.toml` 中固定版本。
- MUST 运行在游戏进程内的代码（`umeshu-sync`、`umeshu-wsi`、Wine 驱动）不安装信号处理器、不引入带运行时的依赖；`umeshu-sync` 不分配内存。
- MUST 跨进程消息只在 `umeshu-protocol` 中定义，不兼容的改动递增 `PROTOCOL_VERSION`。
- SHOULD 新增依赖前说明理由；与 Android 无关的逻辑（如 `umeshu-profile`）保持可在桌面上测试。

平台目标为 Android、Linux 和 macOS。Android 面向高通骁龙与 Adreno GPU 的 ARM64 设备，按系统与驱动能力选择后端，首批跨品牌验证骁龙 8 Gen 2 和 8 Gen 3。桌面适配按宿主架构分别验证。

## 自检

```sh
cargo check --workspace
cargo clippy --workspace
cargo test --workspace
```
