# Wine 客体地址空间原生测试

> 最后更新：2027-01-02 14:08 +08:00

在 Apple Silicon macOS 上，指定启用客体地址实验功能的 Wine 构建目录。该目录需包含与当前源码匹配的 `dlls/ntdll/ntdll.so` 和 Unix 对象文件。

```sh
make -C "$WINE_BUILD" dlls/ntdll/ntdll.so
python3 tests/guest-wine/run.py --wine-build "$WINE_BUILD"
```

每个场景使用新进程。测试以同一组编译选项构建 Wine 的 `virtual.c`、`loader.c` 和 `signal_arm64.c`，链接构建目录中的其余 ntdll 对象。匿名临时文件提供共享节，测试覆盖共享页查询、只读访问、越界局部读取、过期代次拒绝和 TEB 内存提交失败后的槽位恢复。

窗口场景通过 Wine 的虚拟内存函数创建 4 GiB 客体窗口，验证两种大地址标志、TEB 与 PEB 及无重定位表映像的地址差值。16 KiB 宿主页上的实验构建还会检查四个 4 KiB 子页的权限记录、保护页各自首次访问时的异常，以及读写故障区的区分。独立的对照进程验证固定共享页模式在该页尺寸下拒绝窗口配置。

该测试仅验证原生组件。它使用合成映像头和进程内 APC 处理函数，未运行 Windows 指令，未连接 wineserver，无法替代 [PE 探针](../guest-probe/README.md) 的多进程验收。

## macOS 实验包验证

`darwin_abi.py` 链接构建目录中的 `signal_arm64.o`，分别检查当前 SDK 和兼容模式下的线程调度及每线程状态。WoW64 使用连续的 4 KiB 权限表。macOS 的 ARM64EC 在 16 KiB 宿主页及共享页重定位模式下优先查询 `0x10003` 获取连续权限表。每个客体页对应一个字节。Wine 在首次发布布局前将现有权限迁入按需分配的匿名映射，稀疏目录 `0x10002` 的每个有效条目都引用同一份数据。旧版 Wine 或连续地址预留失败时，转译器继续使用稀疏目录。两种查询均返回 40 字节的进程内描述符。ARM64EC 的故障区位于共享区预留空间的第二个宿主页，仅记录操作数寄存器、读写类型和跨页状态。

完整运行测试要求 `RUNTIME_DIR` 指向含 `wine` 和 `fex` 的实验包目录，并设置 `LLVM_MINGW` 和 `WINE_BUILD`。

```sh
python3 tests/guest-wine/darwin_abi.py --wine-build "$WINE_BUILD"
OUT_DIR="$PWD/target/harness/guest-pe" sh tests/guest-probe/build.sh
"$LLVM_MINGW/bin/aarch64-w64-mingw32-clang" -Os -Wl,--no-insert-timestamp,--section-alignment,0x10000 \
  tests/guest-wine/wx_probe.c -o target/harness/guest-pe/wx_probe.exe
python3 tools/verify.py wine --runtime-dir "$RUNTIME_DIR" --guest-probe-dir target/harness/guest-pe \
  --wx-probe target/harness/guest-pe/wx_probe.exe
```

这组测试使用临时前缀，依次验证 x64、x86、x64 启动 x86 和原生 ARM64 代码写入与执行切换。混合权限、线程和跨进程读写由 [macOS 高级场景](../guest-probe/README.md) 验证。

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
