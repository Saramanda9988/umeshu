# 公开测试场景

> 最后更新：2027-01-01 10:44 +08:00

| 场景 | 验证内容 |
| --- | --- |
| `wgl_swap_x86.json`、`wgl_swap_x64.json` | 使用 `sh tests/wgl-probe/build.sh` 构建探针，验证 WGL 后缓冲交换、前缓冲刷新、图像方向、键盘输入和退出 |
| `gdi_click_and_key_x86.json`、`gdi_click_and_key_x64.json` | 点击色块后核对图像，用空格键切换选择，按 Esc 退出并确认私有服务停止 |
| `diagnostics_missing_dll_x86.json`、`diagnostics_missing_dll_x64.json` | 在 `WINEDEBUG=-all` 环境验证 `missing.exe` 缺少必需 DLL 时的实际加载错误 |
| `diagnostics_missing_dll.json` | 模拟加载错误与光盘清理失败同时发生 |
| `audio_samples_x86.json`、`audio_samples_x64.json` | 两次 waveOut 播放分别验证全零与非零 PCM 样本计数，仅将探针播放流静音 |
| `story_save_load_x86.json`、`story_save_load_x64.json` | 运行原创 Win32 短篇，验证空槽读档失败、分支颜色、存档、重启和恢复后的结局 |
| `dxvk_mixed_wsi.json` | Android x64 启动器检查 Windows 环境，x86 子进程验证原生 DXVK 与两次图像呈现 |
| `vn_save_load_example.json` | 模拟剧情选择、存档、重启及读档 |
| `dynamic_animation_example.json` | 模拟动态区域、光标遮罩及声音采样 |
| `perf_example.json` | 模拟性能采样 |
| `matrix_example.json` | 批量执行模拟场景 |

## 真机与模拟器

[Android 验收矩阵](../diagnostic-probe/README.md)提供完整构建和执行命令。x86 与 x64 各执行 12 项，另有 3 项通过 x64 启动器运行 x86 子进程，共 27 项。GDI 优先读取 `target/gdi-probe/`，其次查找 [GDI 探针目录](../gdi-probe/)。WGL、诊断、剧情、混合架构和音频样例要求对应的 Windows 程序与运行时。默认的 `matrix_example.json` 包含 5 个模拟场景。

## 私有游戏

私有游戏使用场景的 `game_key` 引用本机清单，清单中的相对位置以清单所在目录为准。游戏文件和存档保留在本机。

```json
{
  "games": {
    "my-vn-01": {
      "game_dir": "games/example",
      "exe": "game.exe",
      "seed_dir": "saves/example",
      "version": "1.0"
    }
  }
}
```

更多命令见[场景验证说明](../../tools/scenarios/README.md)。
