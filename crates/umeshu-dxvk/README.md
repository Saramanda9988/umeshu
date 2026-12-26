# Umeshu ARM64 Native DXVK Backend

On Android ARM64, 32-bit Windows games use an in-process x86 PE proxy to call
the native ARM64 DXVK Unix backend through Wine’s WoW64 bridge. See the
[runtime design](../../docs/outter/design.md) for the Android graphics architecture.

## Architecture

```text
x86 Game / dxvk_probe_d3d11.exe
    ↓  32-bit stdcall exports & COM vtables
x86 PE Proxies: dxgi.dll + d3d11.dll  (crates/umeshu-dxvk/pe/)
    ↓  dxvk_native.dll (Wine builtin PE) -> WINE_UNIX_CALL (WoW64)
ARM64 Unix Backend: libwine_dxvk_native.so  (crates/umeshu-dxvk/unix/)
    ├─ Generation-tagged, thread-safe opaque handle table (handle_table.hpp)
    ├─ Low-4GiB zero-copy / >4GiB x86 bounce-buffer Map/Unmap bridge
    └─ Native ARM64 DXVK (libdxvk_dxgi.so + libdxvk_d3d11.so + Umeshu WSI)
    ↓
ARM64 Vulkan (libumeshu_vk_loader.so / Turnip / system Vulkan)
```

## Layout

| Path | Role |
| --- | --- |
| `src/lib.rs` | Rust ABI constants and tests for the C header and native build inputs |
| `include/umeshu_dxvk_abi.h` | Fixed-width cross-arch ABI structs, opcodes, handle encoding, `_Static_assert`s (0 implicit padding across 32-bit/64-bit) |
| `include/umeshu_dxvk_d3d11_defs.h` | Windows-ABI-exact COM vtables, IIDs, DXGI/D3D11 descriptors |
| `unix/handle_table.hpp` | Thread-safe generation-tagged handle table; never exposes 64-bit C++ pointers to x86 |
| `unix/backend_dxvk.cpp` | Real ARM64 DXVK Native backend (`libdxvk_dxgi.so` + `libdxvk_d3d11.so` + `DXVK_WSI_UMESHU`) |
| `unix/backend_mock.cpp` | Deterministic software-rasterized D3D11/DXGI backend for host verification |
| `unix/unix_dispatch.cpp` | ABI dispatcher + Wine `__wine_unix_call_funcs` / `__wine_unix_call_wow64_funcs` |
| `pe/dxvk_native_bridge.c` | `dxvk_native.dll` Wine builtin PE bridge (`MemoryWineUnixFuncs` + `__wine_unix_call_dispatcher`) |
| `pe/stamp_wine_builtin.py` | Stamps Wine's 32-byte `"Wine builtin DLL"` DOS stub signature |
| `pe/dxgi_proxy.c`, `pe/d3d11_proxy.c`, `pe/proxy_common.c` | 32-bit x86 COM proxies & bounce-buffer pool |
| `tests/` | ABI layout, handle table concurrency, and full COM proxy E2E triangle + Map/Unmap + readback tests |

## Host Verification

```sh
cargo test -p umeshu-dxvk --locked
make -C crates/umeshu-dxvk host-test
```

## Cross-Compilation (Android ARM64 + x86 PE)

```sh
python3 tools/build_android.py dxvk-native --out-dir target/dxvk-native-dist
```
