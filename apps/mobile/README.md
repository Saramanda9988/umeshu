# Android 验证应用

> 最后更新：2026-12-31 16:42 +08:00

`io.umeshu.mobile` 面向 Android 13 及以上 ARM64 设备。交互验证使用 `MainActivity`，自动化测试使用仅包含于 Debug 构建的 `AutomationActivity`。

```sh
(cd platforms/android && ./gradlew :mobile:assembleDebug)
python3 -m tools.scenarios run tests/scenarios/gdi_click_and_key_x86.json \
  --driver android --serial "$ANDROID_SERIAL"
```

安装 Debug APK 后，控制器通过 `adb shell -T run-as io.umeshu.mobile` 访问应用私有目录 `files/automation/<run_id>`。标识包含 1 到 48 个英文字母、数字、下划线或连字符。控制器以 `.owner` 标记本次创建的目录，使用独立的游戏副本、prefix 和日志。控制器只清理归属标记匹配的目录。会话仍在运行、录制文件传输失败或指定 `--keep-remote` 时保留设备副本。

## 控制与采集

控制器将执行文件、参数及设置保存到 `config.json`，通过 `request.json` 每次发送一条命令。应用消费请求后将相同标识与执行结果保存到 `response.json`。设备侧 `result.json` 记录 `exit_code`、`abnormal`、`stopped`、`private_server_stopped` 和 `diagnostics`。用户按返回键或控制器请求停止时，应等待终态，再检查清理结果。生命周期事件与实时诊断保存在 `events.ndjson`。

`capture` 读取游戏主图层提交的硬件缓冲区，按可见区域裁剪并复核帧号与窗口代号。CPU 呈现时使用 SurfaceView 的 PixelCopy。截图保存在 `frame.png`，回复包含 `source`、`frame`、`generation`、`width` 和 `height`。独立弹窗图层需另行核验。

Python 驱动在自动执行脚本时设置 `unattended=true`，屏蔽额外触摸与游戏按键，保留系统导航、返回和 Esc。手动启动默认允许交互。测试窗口可见时保持亮屏。遇到系统锁屏，图像采集和模拟输入会返回 `blocked` 和 `device_locked`。

人工输入录制默认关闭。取得参与者授权后，通过 `--record-inputs` 开启录制。控制器将 `inputs.ndjson` 复制到本机报告目录后再清理设备副本。使用 `record-convert` 将记录转换为场景。设备侧也可在 `config.json` 通过 `replay_inputs` 指定同目录中的录制文件。回放故障会出现在 `automation_error` 中。

桌面端通过 `host-result.json` 保存筛选后的宿主终态，`result.json` 用于场景判定。完整构建步骤见 [27 项真机验收](../../tests/diagnostic-probe/README.md)。更多示例见[场景验证说明](../../tools/scenarios/README.md)和[公开场景](../../tests/scenarios/README.md)。
