# Wine 客体地址空间原生测试

> 最后更新：2027-01-01 12:41 +08:00

在 Apple Silicon macOS 上，指定启用客体地址实验功能的 Wine 构建目录。该目录需包含与当前源码匹配的 `dlls/ntdll/ntdll.so` 和 Unix 对象文件。

```sh
make -C "$WINE_BUILD" dlls/ntdll/ntdll.so
python3 tests/guest-wine/run.py --wine-build "$WINE_BUILD"
```

测试将 Wine 的 `virtual.c` 编译到独立的原生程序，链接同一构建目录中的其他 ntdll 对象。每个场景使用新进程。测试进程通过匿名临时文件创建共享节，验证共享页查询、只读访问、越界局部读取和过期代次拒绝。窗口场景通过 Wine 的预留、视图及虚拟内存函数创建 4 GiB 窗口，检查两种大地址标志、TEB 与 PEB、无重定位表映像的地址差值和保护拒绝。另一个子进程独立验证 16 KiB 宿主页对试验执行的限制。

该测试仅验证原生组件。它使用合成映像头和进程内 APC 处理函数，未运行 Windows 指令，未连接 wineserver，无法替代 [PE 探针](../guest-probe/README.md) 的多进程验收。

## GDI 服务

原生测试另行编译 Wine 的 `wow64win/gdi.c`，验证完整数组范围、字形索引模式、压缩位图拒绝、画笔位图长度，以及 `OUTLINETEXTMETRIC32` 的字节偏移和短缓冲区保护。该测试使用模拟的原生字体度量值。

设置 `LLVM_MINGW` 后，脚本同时编译独立 PE32 探针 `gdi_probe.exe`，输出目录可通过 `--out-dir` 选择。独立编译使用以下命令。

```sh
mkdir -p target/harness/guest-wine
"$LLVM_MINGW/bin/i686-w64-mingw32-clang" -Wl,--no-insert-timestamp -Os tests/guest-wine/gdi_probe.c \
  -lgdi32 -luser32 -o target/harness/guest-wine/gdi_probe.exe
```

在有 Win32 图形驱动、可缩放字体和本项目配套 `win32u.dll` 的环境中执行探针，无须参数。成功要求标准输出含 `PASS guest_gdi11` 且退出码为 0。探针对文本度量、剪裁区域、坐标变换、位图画笔和内置窗口函数标识分别执行检查。恒等模式和窗口模式应使用同一探针、字体及图形驱动。

构建目录含 `wow64win.dll` 且设置 `LLVM_MINGW` 时，测试按 Win32k 服务编号逐项核对 DLL 导出的两份表，要求窗口模式表中的每个受支持入口都与普通模式指向同一实现，其他入口都为空。以下命令可单独检查一个或多个已编译的 DLL。

```sh
make -C "$WINE_BUILD" dlls/wow64win/all
python3 tests/guest-wine/check_services.py --llvm-readobj "$LLVM_MINGW/bin/llvm-readobj" \
  "$WINE_BUILD/dlls/wow64win/aarch64-windows/wow64win.dll"
```
