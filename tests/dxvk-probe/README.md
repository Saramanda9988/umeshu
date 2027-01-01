# Direct3D probes for DXVK and DXMT

> Last updated: 2027-01-01 15:06 +08:00

These Windows PE programs test D3D8 through D3D11 on both host platforms.
In a 64-bit process, `dlls.d3d_arm64ec` reports whether Wine's `RtlIsEcCode`
identified ARM64EC code in the loaded Direct3D image. A missing query or a
32-bit caller yields `null`. Require `true` when verifying ARM64EC together
with successful graphics calls and a matching pixel readback.

## Build

The full build uses MinGW-w64 for both i686 and x86_64. Pass `x86` or `x64`
to Make for a single target.

```sh
make -C tests/dxvk-probe all
# or via the Android build tool:
python3 tools/build_android.py dxvk-probes
```

The separate `make -C tests/dxvk-probe d3d11-map` target exercises dynamic
vertex data, writable staging buffers, and mapped 2D and 3D textures. The
macOS guest matrix runs the x64 executable against ARM64EC DXMT. All four
checks require the guest to access the returned memory and verify its contents.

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
