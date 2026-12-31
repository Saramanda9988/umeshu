# Umeshu DXMT bridge for Apple Silicon

Last updated 2026-12-31 14:02 +08:00

The [x86 PE proxies](pe/) forward DXGI and Direct3D 8, 9, 9Ex, 10, 10.1
and 11 calls through Wine 12 to an [ARM64 Unix library](unix/). The
[Rust crate](src/lib.rs) checks the [fixed-width ABI](include/) and build
inputs. All native build products default to `../../target/dxmt-native`.

## Rendering

| UMESHU_DXMT_NATIVE_BACKEND | Implementation |
| --- | --- |
| `dxmt` | Native DXMT dylibs with WineMetal window callbacks and DXMT shader translation |
| `metal` | Metal color rendering, runtime MSL compilation, IOSurface presentation and synchronous readback |
| `mock` | Deterministic CPU rasterization for headless tests |
| `auto` or unset | Try DXMT, then Metal on macOS. Software fallback requires `UMESHU_DXMT_NATIVE_ALLOW_MOCK=1` |

For native DXMT, `UMESHU_DXMT_NATIVE_DIR` locates the six libraries
`winemetal`, `dxgi`, `d3d11`, `d3d10core`, `d3d9` and `d3d8`.
Individual `UMESHU_DXMT_NATIVE_*_DYLIB` overrides take precedence.
The direct renderer supports position and color input and legacy diffuse
triangles. It retains shader objects and uses built-in Metal shaders for
this subset. General DXBC execution requires native DXMT.

The PE side owns a top-down BGRA DIB and memory DC for GDI drawing on
compatible DXGI and D3D9 surfaces. The Unix side transfers pixels during
GetDC and ReleaseDC. The interop layer uses the application's existing
Direct2D library.

## Verification

The [Makefile](Makefile) provides `host-test`, `unix-dylib` and `pe-x86`.
The [COM tests](tests/) compare mock frame hashes and reuse the same
scenes for Metal. The Metal test accepts `--json`. It reports completed
GPU commands and readback checksums, or exits with status 77 when no
Metal device is visible. Shader compilation and GPU execution errors
fail the tests. The loader fixture verifies ABI calls independently of
a full Wine installation.
