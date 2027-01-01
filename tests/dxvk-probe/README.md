# DXVK D3D11 Probe

Standalone Windows PE test program for comparing x86 DXVK against Umeshu's ARM64
native DXVK backend in [`crates/umeshu-dxvk/`](../../crates/umeshu-dxvk/).

## Build

Requires an i686 (and optionally x86_64) MinGW-w64 toolchain (`i686-w64-mingw32-clang`
or `i686-w64-mingw32-gcc`):

```sh
make -C tests/dxvk-probe x86
# or via the Android build tool:
python3 tools/build_android.py dxvk-probes
```

## D3D9 indexed comparison

Run `make -C tests/dxvk-probe indexed` to build the additional x86 and x64
indexed draws. Compare each `dxvk_probe_d3d9_indexed` executable with the
ordinary D3D9 probe on the same device and backend. Both draw the same
triangle. The indexed variant locks a 16-bit index buffer at byte offset 2,
binds it, draws from element 1 and unbinds the buffer. Check the reported
HRESULTs and require identical FNV-1a readbacks and balanced object counts.

## D3D11 scenario

1. Dynamically loads `dxgi.dll` and `d3d11.dll` (and detects whether `dxvk_native.dll` is loaded).
2. Calls `CreateDXGIFactory1`, `EnumAdapters1`, and `GetDesc1`.
3. Creates a Win32 window and calls `D3D11CreateDeviceAndSwapChain`.
4. Creates a dynamic vertex buffer and uploads a colored triangle via `Map`/`Unmap`.
5. Creates SM4.0 vertex/pixel shaders (embedded MD5-signed DXBC, no `d3dcompiler_47.dll` required) and input layout.
6. Clears the backbuffer RTV, draws the triangle, copies to a staging texture, and reads back pixels via `Map(D3D11_MAP_READ)`.
7. Calls `Present`, releases the backbuffer/RTV, calls `ResizeBuffers`, and calls `Present` again.
8. Emits a JSON summary with DLL load flags, HRESULTs, adapter info, FNV-1a pixel checksum, corner/center RGBA samples, and COM create/release counts.
