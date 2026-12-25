"""Check Vulkan compute shader bindings and the Rust and C++ modules."""
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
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
