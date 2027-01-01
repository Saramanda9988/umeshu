# Umeshu DXMT bridge for Apple Silicon

Last updated 2027-01-01 10:51 +08:00

The [x86 PE proxies](pe/) forward DXGI and Direct3D 8, 9, 9Ex, 10, 10.1
and 11 calls through Wine 12 to the [ARM64 Unix bridge](unix/). The
[Rust crate](src/lib.rs) checks the [fixed-width ABI](include/) and build
inputs. The Makefile writes build products to `../../target/dxmt-native`.

## Rendering

The production bridge loads all six DXMT libraries from
`UMESHU_DXMT_NATIVE_DIR`. The set consists of `winemetal.dylib`,
`dxgi.dylib`, `d3d11.dylib`, `d3d10core.dylib`, `d3d9.dylib` and
`d3d8.dylib`. Explicit `UMESHU_DXMT_NATIVE_*_DYLIB` overrides take
precedence. Missing libraries or required exports fail initialization
and generate a graphics diagnostic. The default backend and the values
`auto` and `dxmt` all select DXMT. Only host-test executables contain
the deterministic mock renderer.

The [planner](../umeshu-launch/src/graphics/dxmt.rs) chooses the complete
`x32-native` set for x86, with `x32` PE as an alternative. For x64 it
prefers `arm64ec` PE followed by `x64` PE. The PE variants use the WineMetal
builtin and ARM64 Unix module. The native and PE implementations both
present through WineMetal's offscreen host sender or Wine's window driver.

The PE side owns a top-down BGRA DIB and memory DC for GDI drawing on
compatible DXGI and D3D9 surfaces. The Unix side transfers pixels during
GetDC and ReleaseDC. The interop layer uses the application's existing
Direct2D library.

## Verification

Run these commands from the repository root. The last two require a full
macOS runtime in `target/macos-runtime/dxmt`. Override `DXMT_DIR` with
an absolute directory for a staged package.

```sh
make -C crates/umeshu-dxmt host-test
make -C crates/umeshu-dxmt native-test
make -C crates/umeshu-dxmt gpu-test
```

`host-test` checks COM behavior with deterministic CPU rendering, ABI layout,
failure handling and host transport. `native-test` loads the packaged
`dxmt_native.so` and calls the Wine WoW64 dispatch table to require native
DXMT and checks rejection of missing libraries and retired backends.
`gpu-test` additionally requires a Metal device. It verifies a D3D8
fixed-function triangle, D3D9 pixel shader output, D3D10 and D3D11 DXBC
triangles and seven D3D11 frames including popup routing and resize. The protocol receiver and Wine window
identifier are simulated. Game launch requires separate Wine testing.

`python3 tools/eval_dxmt_parity.py --gpu-dir target/macos-runtime/dxmt`
includes the GPU test in the comparison with DXVK. Omitting the argument
leaves hardware verification explicitly untested.
