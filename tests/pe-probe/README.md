# 控制台 PE 回归探针

在仓库根目录构建。需要两种目标的 llvm-mingw 或 MinGW-w64，可通过 `CC_X86`、`CC_X64` 指定编译器路径，通过 `OUT_DIR` 指定输出目录。

```sh
make -C tests/pe-probe
wine target/pe-probe/pe_probe_x86.exe
wine target/pe-probe/pe_probe_x64.exe
```

桌面 Wine 可用作对照。Android 上通过运行时自检分别执行两个 EXE，保存标准输出、标准错误、退出码及实际加载的模块，用于持续回归验证 Wine + FEX（WoW64 / ARM64EC）与子进程派生。

| 检查 | 预期结果 |
| --- | --- |
| 程序位数 | `COMPILE_ARCH=x86` 对应 `PTR_SIZE=4`，`x64` 对应 `8`。`IS_WOW64` 和 `NATIVE_ARCH` 记录 Win32 API 在本机的返回值 |
| 转译运算 | 两种位数均应输出 `ARITH_CHECKSUM=1E1A1D72`。校验覆盖 32 位整数回绕、循环移位及双精度运算；不匹配时返回 2 |
| 子进程 | 父进程核对管道中的子进程 PID、位数、`CHILD_OK=1` 和退出码，成功时输出 `CHILD_SPAWN_OK=1`，失败时返回 3 |
| 完整通过 | 最后一行为 `UMESHU_PE_PROBE_PASS`，退出码为 0 |

若没有版本行，先查加载器启动状态和模块机器类型。单独运行任一探针并传入 `--child` 可核对子进程的三行输出。
