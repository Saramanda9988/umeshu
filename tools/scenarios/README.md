# 游戏场景验证

> 最后更新：2027-01-01 10:43 +08:00

从仓库根目录执行。默认的 `mock` 驱动启动模拟播放器，五个示例验证脚本判据、报告生成和故障处理。游戏兼容性以实际设备与运行时为准。

```sh
python3 -m tools.scenarios validate tests/scenarios/*.json
python3 tools/verify.py scenario
python3 -m tools.scenarios matrix tests/scenarios/matrix_example.json --driver mock --repeats 2
```

[公开场景与私有游戏清单](../../tests/scenarios/README.md)列出输入格式。[Android 真机验收](../../tests/diagnostic-probe/README.md)包含 27 项 Win32 场景的构建、批量运行命令与判据。

## 实际运行

```sh
python3 -m tools.scenarios run tests/scenarios/gdi_click_and_key_x86.json \
  --driver macos --player-bin "$PLAYER" --runtime-dir "$RUNTIME"
python3 -m tools.scenarios run tests/scenarios/diagnostics_missing_dll_x64.json \
  --driver android --serial "$ANDROID_SERIAL"
```

[macOS 播放器](../../platforms/macos/README.md)读取控制目录内的 `settings.json`。图像采集和输入控制要求宿主呈现。macOS 宿主模式支持 Apple OpenGL 离屏呈现。显式启用 Wine 原生窗口或缺少必要地址空间权限时，场景会报告相应限制。[Android 验证应用](../../apps/mobile/README.md)要求安装 Debug APK。图像采集和交互测试需要解锁屏幕。

每次运行使用独立游戏副本与 Wine prefix，`relaunch` 在同次测试内保留副本和存档。原目录和存档种子应位于报告目录之外，来源含符号链接时拒绝复制。默认清理仅针对本次创建的副本。结束时核对原游戏目录的文件清单与 SHA-256。

## 证据和判定

报告默认保存到 `target/harness/`。`python3 tools/verify.py scenario` 的外层 `result.json` 指向 `scenario-run`。单项结果查看 `result.json` 和 `report.html`，批量结果查看 `matrix-result.json` 和 `matrix-report.html`。

| 字段或文件 | 含义 |
| --- | --- |
| `status`、`verdict` | 场景判定、原因和失败步骤。仅 `passed` 计入通过 |
| `host_outcome` | 宿主终态、主因事件和结构化诊断。预期加载失败的场景可以在宿主异常退出时通过 |
| `events.ndjson`、`host-result.json` | 宿主事件与终态的筛选副本，保留会话标识和原始错误码 |
| `session-report.json` | 宿主报告存在时导出的诊断和部分计划字段 |
| `phase-1` 等目录 | 重启之前各次启动的证据 |
| `game_dir_integrity` | 原游戏目录测试前后的文件数量及摘要检查 |

`run` 的退出码 0 表示通过，1 表示断言失败，2 表示缺少运行条件，3 表示测试工具错误。用 `after` 关联动作与后续观测，检查新输出或新帧。`assert_exit` 可以要求 `private_server_stopped=true`，缺少明确清理证据时该断言失败。用户请求停止时查看 `stopped`，同时检查 `abnormal` 和清理事件。

`assert_audio`、音频统计等待、`audio` 能力声明或性能模式启用播放流计数。缺少测量证据时音频断言报告 `blocked`，静音样本计数为 0。`min_samples` 与 `max_samples` 限定非零声道样本数。该测试仅验证播放数据，无法判断语音内容、扬声器音量或音画同步。

## 录制和比较

人工输入录制默认关闭。取得参与者授权后显式传入 `run --record-inputs`。输出的 `inputs.ndjson` 包含游戏内容坐标、相对时间及可能的输入文本，权限为 `0600`。重启前的文件位于相应的 `phase-1` 等目录。导出遇到同名文件时保留原件，命令行会提示保留位置。没有收到人工输入时可能没有录制内容。

```sh
python3 -m tools.scenarios record-convert DIR/inputs.ndjson \
  --out replay.json --id replay --game-key my-vn-01
python3 -m tools.scenarios run replay.json --driver android --manifest games.json
python3 -m tools.scenarios compare base.json candidate/matrix-result.json
```

`baseline-create` 和 `baseline-update` 需提供版本、审核者与备注。Windows 参考样本与 Umeshu 历史样本分别管理。`perf` 执行重复测量，`perf-compare` 比较结果。性能模式跳过图像断言与截图。输入响应时间包含控制器通信开销。

## 本地证据与隐私

诊断导出采用字段白名单，省略启动参数、用户环境变量和原始日志尾部。私有游戏报告默认省略标准输出和标准错误副本。完整的本地报告可能含有敏感配置。需要保留时，单项命令 `run --keep-workspace` 将桌面工作副本保存在报告目录之外的私有目录，Android 使用 `--keep-remote` 保留设备应用私有目录。分享前检查截图、场景标签和录制内容。
