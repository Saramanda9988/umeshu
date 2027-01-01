# 客体图形接口验证

> 最后更新：2027-01-01 12:28 +08:00

检出 Wine 与 DXMT 子模块后，以下命令在宿主上检查 OpenGL、Vulkan 和 WineMetal 的 WoW64 分派表，查找缺失的地址转换、重复分派及未经分类的 Vulkan 快速调用。

```sh
python3 tests/guest-gl/verify_guest_gl.py --static-only
```

Apple Silicon macOS 可运行原生测试。指定使用 `--guest-experimental` 配置的 Wine 构建目录，测试将使用该目录中的 Unix 对象。输出目录默认为 `target/harness/guest-gl`。

```sh
make -C "$WINE_BUILD" dlls/ntdll/ntdll.so dlls/win32u/win32u.so dlls/opengl32/opengl32.so dlls/winevulkan/winevulkan.so
python3 tests/guest-gl/verify_guest_gl.py --wine-build "$WINE_BUILD" --out-dir target/harness/guest-gl
```

原生测试使用模拟驱动和布局提供方，调用 Wine 的 Unix 桥及 WineMetal 的实际分派函数，检查缓冲区偏移、映射长度、句柄、嵌套地址、拒绝规则与调用后线程状态。系统保留低 4 GiB 时，三组低地址内存解引用单独标记为 `SKIP`。高地址测试仍须通过。真实动态库查询和旧版 ntdll 兼容性另见 `tests/guest-winemetal/run.sh`。

指定 `LLVM_MINGW` 时，脚本额外编译 x86 OpenGL 探针。独立编译命令为

```sh
mkdir -p target/harness/guest-gl
"$LLVM_MINGW/bin/i686-w64-mingw32-clang" -O2 -Wl,--no-insert-timestamp tests/guest-gl/guest32_gl_probe.c \
  -lopengl32 -lgdi32 -luser32 -o target/harness/guest-gl/guest32_gl_probe.exe
```

离线编译结果与设备执行结果分别记录。实际运行 `guest32_gl_probe.exe` 时，退出码 0 且输出 `PASS guest32_gl_probe` 表示创建上下文、客户端顶点数组、非零缓冲区偏移、映射内容和解除映射通过。退出码 9 表示缺少所需扩展。
