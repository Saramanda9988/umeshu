"""Unit tests for the pruned FFmpeg 7.1.6 codec list in tools/build_android.py."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
BUILD_ANDROID = ROOT / "tools" / "build_android.py"

COMPONENT_FLAGS = ("demuxer", "parser", "bsf", "decoder")


def _extract_ffmpeg_lists() -> dict[str, list[str]]:
    text = BUILD_ANDROID.read_text(encoding="utf-8")
    lists: dict[str, list[str]] = {}
    for kind in COMPONENT_FLAGS:
        matches = re.findall(rf"--enable-{kind}=([a-z0-9_,]+)", text)
        if len(matches) != 1:
            raise AssertionError(
                f"expected exactly one --enable-{kind}= flag in build_android.py, found {len(matches)}"
            )
        lists[kind] = matches[0].split(",")
    return lists


class FfmpegCodecsConfigTest(unittest.TestCase):
    def test_no_duplicates_or_empty_entries(self) -> None:
        lists = _extract_ffmpeg_lists()
        for kind, items in lists.items():
            with self.subTest(kind=kind):
                self.assertTrue(all(items), f"empty entry in --enable-{kind}")
                self.assertEqual(
                    len(items),
                    len(set(items)),
                    f"duplicate entries in --enable-{kind}: {items}",
                )

    def test_no_external_lib_prefixes(self) -> None:
        lists = _extract_ffmpeg_lists()
        for kind, items in lists.items():
            external = [name for name in items if name.startswith("lib")]
            with self.subTest(kind=kind):
                self.assertEqual(
                    external,
                    [],
                    f"external library entries forbidden in --enable-{kind}: {external}",
                )

    def test_configure_block_has_no_inline_comments_after_continuations(self) -> None:
        text = BUILD_ANDROID.read_text(encoding="utf-8")
        marker = "./configure --target-os=android --arch=aarch64 --enable-cross-compile \\"
        idx = text.find(marker)
        self.assertNotEqual(idx, -1, "FFmpeg configure command not found")
        block = text[idx:]
        for line in block.splitlines():
            stripped = line.strip()
            self.assertFalse(
                stripped.startswith("#"),
                f"comment line breaks shell line continuation in FFmpeg configure block: {line!r}",
            )
            if not line.rstrip().endswith("\\"):
                break

    def test_target_components_present(self) -> None:
        lists = _extract_ffmpeg_lists()

        expected_demuxers = {"flv", "bink", "smacker", "ivf", "obu", "flac"}
        self.assertTrue(
            expected_demuxers.issubset(lists["demuxer"]),
            f"missing demuxers: {sorted(expected_demuxers - set(lists['demuxer']))}",
        )

        expected_parsers = {"av1", "opus", "vp8", "vp9", "flac"}
        self.assertTrue(
            expected_parsers.issubset(lists["parser"]),
            f"missing parsers: {sorted(expected_parsers - set(lists['parser']))}",
        )

        expected_decoders = {
            "av1",
            "opus",
            "flac",
            "vp6",
            "vp6f",
            "vp6a",
            "msvideo1",
            "msrle",
            "huffyuv",
            "utvideo",
            "bink",
            "binkaudio_dct",
            "binkaudio_rdft",
            "smackvid",
            "smackaud",
            "truemotion1",
            "truemotion2",
            "flv",
            "qtrle",
        }
        self.assertTrue(
            expected_decoders.issubset(lists["decoder"]),
            f"missing decoders: {sorted(expected_decoders - set(lists['decoder']))}",
        )


if __name__ == "__main__":
    unittest.main()
