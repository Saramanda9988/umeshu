"""Check Vulkan compute shader bindings and the Rust and C++ modules."""
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
DISPLAY = ROOT / "crates/umeshu-display"
SHADERS = DISPLAY / "shaders"
RUST_MODULE = DISPLAY / "src/shaders_spv.rs"
COMPILER = ROOT / "tools/compile_display_shaders.py"
UMBRELLA = "all_display_shaders_spv.h"
UPSCALE_PUSH = "src_w src_h dst_w dst_h full_frame tiles_x"

# Descriptor names in binding order, then push constants in byte order.
INTERFACES = {
    "anime4k_fast_luma": (
        "uInput uGrad active_tiles diff_state",
        "src_w src_h full_frame tiles_x reserved0 reserved1",
    ),
    "anime4k_fast_upscale": ("uInput uGrad uOutput active_tiles diff_state", UPSCALE_PUSH),
    "damage_overlay": (
        "uOutput active_tiles diff_state",
        "dst_w dst_h scale_factor full_frame tiles_x color_abgr",
    ),
    "dedither": (
        "uInput uOutput active_tiles diff_state",
        "src_w src_h full_frame tiles_x reserved0 reserved1",
    ),
    "display_style": (
        "uInput uOutput active_tiles diff_state",
        "dst_w dst_h scale_factor full_frame tiles_x mode",
    ),
    "fsr1_easu": ("uInput uOutput active_tiles diff_state", UPSCALE_PUSH),
    "fsr1_rcas": (
        "uEasu uOutput active_tiles diff_state",
        "dst_w dst_h full_frame tiles_x sharpness reserved",
    ),
    "tile_diff": ("uCurrent uPrevious diff_state", "width height tiles_x tiles_y"),
    "tile_expand": ("diff_state active_tiles", "tiles_x tiles_y radius_tiles force_all"),
    "tile_finalize_indirect": ("diff_state cmd", ""),
}


def find_tool(name: str) -> str | None:
    return shutil.which(name) or shutil.which(name, path="/opt/homebrew/bin")


class DisplayShaderTest(unittest.TestCase):
    def test_shader_files_and_umbrella(self) -> None:
        self.assertEqual({p.stem for p in SHADERS.glob("*.comp")}, set(INTERFACES))
        headers = sorted(f"{name}_spv.h" for name in INTERFACES)
        self.assertEqual({p.name for p in SHADERS.glob("*_spv.h")}, {*headers, UMBRELLA})
        umbrella = (SHADERS / UMBRELLA).read_text(encoding="ascii")
        self.assertEqual(re.findall(r'^#include "(.+)"$', umbrella, re.MULTILINE), headers)

    def test_cpp_umbrella(self) -> None:
        source = f'#include "{UMBRELLA}"\n'
        for name in INTERFACES:
            symbol = f"umeshu_display_shaders::kShader_{name}_spv"
            source += f'static_assert({symbol}[0] == 0x07230203, "{name} magic");\n'
            source += f'static_assert({symbol}_words * 4 == {symbol}_bytes, "{name} size");\n'
        subprocess.run(
            ["c++", "-std=c++11", "-fsyntax-only", "-I", SHADERS, "-x", "c++", "-"],
            input=source, text=True, check=True,
        )

    def shader_words(self, name: str) -> list[int]:
        header = (SHADERS / f"{name}_spv.h").read_text(encoding="ascii")
        symbol = f"kShader_{name}_spv"
        declaration = f"alignas(4) static constexpr uint32_t {symbol}[] = {{"
        self.assertIn(declaration, header)
        self.assertIn(f"{symbol}_words = sizeof({symbol}) / sizeof(uint32_t);", header)
        self.assertIn(f"{symbol}_bytes = sizeof({symbol});", header)
        body = header.split(declaration, 1)[1].split("};", 1)[0]
        return [int(word, 16) for word in body.strip().rstrip(",").split(",")]

    def test_rust_and_cpp_spirv_match(self) -> None:
        rust = RUST_MODULE.read_text(encoding="ascii")
        constants = re.findall(r"pub const (\w+)_SPV: &\[u32\] = &\[([^\]]+)\];", rust)
        self.assertCountEqual([key for key, _ in constants], [name.upper() for name in INTERFACES])
        bodies = dict(constants)
        for name in INTERFACES:
            with self.subTest(shader=name):
                words = self.shader_words(name)
                self.assertGreater(len(words), 5)  # Module header plus instructions.
                self.assertEqual(words[0], 0x07230203)
                body = bodies[name.upper()].strip().rstrip(",")
                self.assertEqual([int(word, 16) for word in body.split(",")], words)

    def test_compiled_interfaces(self) -> None:
        disassembler = find_tool("spirv-dis")
        if not disassembler:
            self.skipTest("spirv-dis unavailable")
        for name, (descriptors, push) in INTERFACES.items():
            with self.subTest(shader=name):
                words = self.shader_words(name)
                asm = subprocess.check_output(
                    [disassembler, "-"], input=struct.pack(f"<{len(words)}I", *words)
                ).decode()
                size = "1 1 1" if name == "tile_finalize_indirect" else "8 8 1"
                self.assertIn(f"OpExecutionMode %main LocalSize {size}", asm)
                bindings = re.findall(r"OpDecorate %(\w+) Binding (\d+)", asm)
                expected = [(var, str(i)) for i, var in enumerate(descriptors.split())]
                self.assertCountEqual(bindings, expected)
                for var in descriptors.split():
                    self.assertIn(f"OpDecorate %{var} DescriptorSet 0", asm)

                blocks = {
                    "DiffState": "dirty_tile_count bbox_min_tx bbox_min_ty bbox_max_tx "
                                 "bbox_max_ty active_tile_count reserved0 reserved1 dirty_bitmap",
                    "Push": push,
                    "ActiveTiles": "packed_coords" if "active_tiles" in descriptors else "",
                    "IndirectCmd": "x y z" if "cmd" in descriptors else "",
                }
                for block, fields in blocks.items():
                    offsets = re.findall(rf"OpMemberDecorate %{block} (\d+) Offset (\d+)", asm)
                    self.assertEqual(len(offsets), len(fields.split()), block)
                    for i, field in enumerate(fields.split()):
                        self.assertIn((str(i), str(4 * i)), offsets)
                        self.assertIn(f'OpMemberName %{block} {i} "{field}"', asm)
                if push:
                    types = " ".join("%float" if f == "sharpness" else "%uint" for f in push.split())
                    self.assertIn(f"%Push = OpTypeStruct {types}\n", asm)

    def test_effect_math(self) -> None:
        """Exercise the GLSL pixel functions on the CPU, including image edges."""
        compiler = find_tool("clang++")
        if not compiler:
            self.skipTest("Clang vector extensions unavailable")

        def kernel(name: str, start: str) -> str:
            source = (SHADERS / f"{name}.comp").read_text()
            body = source[source.index(start):source.index("void main()")]
            # GLSL decimal literals are single precision by default.
            return re.sub(r"(\d+\.\d+)", r"\1f", body)

        # Map the small subset of GLSL used by the pixel functions onto
        # Clang vectors. Dispatch and layout are checked separately.
        source = """
#include <algorithm>
#include <cassert>
using vec3 = float __attribute__((ext_vector_type(3)));
using vec4 = float __attribute__((ext_vector_type(4)));
using ivec2 = int __attribute__((ext_vector_type(2)));
using uvec2 = unsigned __attribute__((ext_vector_type(2)));
vec3 rgb3(float a) { return (vec3)a; }
vec3 rgb3(float a, float b, float c) { return (vec3){a,b,c}; }
vec4 rgba4(vec3 c, float a) { return (vec4){c.x,c.y,c.z,a}; }
#define vec3(...) rgb3(__VA_ARGS__)
#define vec4(...) rgba4(__VA_ARGS__)
#define ivec2(...) (ivec2){__VA_ARGS__}
struct { int src_w = 7, src_h = 7; unsigned mode = 0, dst_w, dst_h, scale_factor; } pc;
vec4 uInput[7][7];
vec4 texelFetch(vec4 a[][7], ivec2 p, int) {
    assert(p.x >= 0 && p.y >= 0 && p.x < pc.src_w && p.y < pc.src_h);
    return a[p.y][p.x];
}
template<class T> T abs(T v) { return __builtin_elementwise_abs(v); }
template<class T> T max(T a, T b) { return __builtin_elementwise_max(a, b); }
template<class T> vec3 mix(vec3 a, vec3 b, T t) { return a + (b - a) * t; }
float smoothstep(float a, float b, float v) {
    float t = std::clamp((v - a) / (b - a), 0.f, 1.f);
    return t * t * (3 - 2 * t);
}
"""
        source += kernel("dedither", "vec4 sampleAt")
        source += kernel("display_style", "vec3 treatment")
        # Run the shader's coordinate and clipping logic up to the image read.
        overlay = (SHADERS / "damage_overlay.comp").read_text()
        source += """
using uint = unsigned;
#define uvec2(...) (uvec2){__VA_ARGS__}
void overlayTile(uvec2 tile, uvec2 gl_LocalInvocationID, bool pixels[26][38]) {
"""
        source += overlay[overlay.index("uint tile_px"):overlay.index("vec4 pixel = imageLoad")]
        source += """
            assert(dst_pos.x < pc.dst_w && dst_pos.y < pc.dst_h);
            pixels[dst_pos.y][dst_pos.x] = true;
        }
    }
}
"""
        source += """
int main() {
    for (unsigned scale : {1u, 2u}) {
        pc.scale_factor = scale;
        pc.dst_w = 19 * scale;
        pc.dst_h = 13 * scale;
        bool pixels[26][38] = {};
        for (unsigned y = 0; y < 16; ++y) for (unsigned x = 0; x < 24; ++x)
            overlayTile(uvec2(x/8, y/8), uvec2(x%8, y%8), pixels);
        const unsigned side = 8 * scale;
        for (unsigned y = 0; y < pc.dst_h; ++y) for (unsigned x = 0; x < pc.dst_w; ++x) {
            unsigned left = x/side*side, top = y/side*side;
            unsigned right = std::min(left + side, pc.dst_w), bottom = std::min(top + side, pc.dst_h);
            assert(pixels[y][x] == (x == left || y == top || x+1 == right || y+1 == bottom));
        }
    }
    const vec4 black = {0,0,0,1}, white = {1,1,1,1};
    // Flat fill, vertical and diagonal strokes, hard edge, dot, plus and X.
    for (int pattern = 0; pattern < 7; ++pattern) {
        for (int y = 0; y < 7; ++y) for (int x = 0; x < 7; ++x) {
            bool ink[] = {false, x == 3, x == y, x >= 3, x == 3 && y == 3, x == 3 || y == 3, x == y || x + y == 6};
            uInput[y][x] = ink[pattern] ? black : white;
        }
        for (int y = 0; y < 7; ++y) for (int x = 0; x < 7; ++x)
            assert(peak(abs(resolve(ivec2(x,y)) - uInput[y][x])) == 0);
    }
    auto checker = [](vec4 a, vec4 b) {
        for (int y = 0; y < 7; ++y) for (int x = 0; x < 7; ++x)
            uInput[y][x] = (x + y) % 2 ? a : b;
        for (int y = 0; y < 7; ++y) for (int x = 0; x < 7; ++x)
            assert(peak(abs(resolve(ivec2(x,y)) - (a + b) * .5f)) < 1e-5f);
    };
    checker(black, white);
    checker((vec4){1,0,0,.7f}, (vec4){0,.297f,0,.7f});
    pc.src_w = pc.src_h = 2;
    assert(peak(abs(resolve(ivec2(1,1)) - (uInput[0][0] + uInput[0][1]) * .5f)) < 1e-5f);
    pc.src_w = 1;
    assert(peak(abs(resolve(ivec2(0,0)) - uInput[0][0])) == 0);
    vec3 gray = vec3(.5f);
    for (pc.mode = 0; pc.mode < 4; ++pc.mode) {
        auto a = treatment(gray, (uvec2){0,0}), b = treatment(gray, (uvec2){1,1});
        if (pc.mode == 0) assert(a.x == gray.x && a.y == gray.y && a.z == gray.z);
        if (pc.mode == 1 || pc.mode == 2) assert(a.x != b.x && a.y != b.y);
        if (pc.mode == 3) assert(a.x > a.y && a.y > a.z && a.x == b.x);
    }
}
"""
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "effects"
            subprocess.run([compiler, "-std=c++17", "-x", "c++", "-", "-o", binary],
                           input=source, text=True, check=True)
            subprocess.run([binary], check=True)

    def test_generated_files_are_current(self) -> None:
        for tool in ("glslangValidator", "spirv-val"):
            if not find_tool(tool):
                self.skipTest(f"{tool} unavailable")
        result = subprocess.run(
            [sys.executable, COMPILER, "--check"], cwd=ROOT, text=True,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        )
        self.assertEqual(result.returncode, 0, result.stdout)


if __name__ == "__main__":
    unittest.main()
