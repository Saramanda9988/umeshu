import json
import sys
import tempfile
import threading
import unittest
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parent.parent / "tools"
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

import diff_compare
import pc_game_bridge


class PcGameBridgeTest(unittest.TestCase):
    def setUp(self) -> None:
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        game = self.root / "Sample VN"
        (game / "data").mkdir(parents=True)
        (game / "game.exe").write_bytes(b"MZ" + b"\x00" * 512)
        (game / "uninstall.exe").write_bytes(b"MZ" + b"\x00" * 128)
        (game / "UnityPlayer.dll").write_bytes(b"MZ" + b"\x00" * 4096)
        (game / "data" / "archive 01.xp3").write_bytes(bytes(range(256)) * 16)
        (game / "data" / "日本語.txt").write_bytes("こんにちは".encode("utf-8"))

        self.server, self.index = pc_game_bridge.create_server(
            [self.root],
            host="127.0.0.1",
            port=0,
            small_threshold=1024,
        )
        self.port = self.server.server_address[1]
        self._thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self._thread.start()

    def tearDown(self) -> None:
        self.server.shutdown()
        self.server.server_close()
        self._tmp.cleanup()

    def _get_json(self, path: str) -> dict:
        with urllib.request.urlopen(f"http://127.0.0.1:{self.port}{path}") as resp:
            return json.loads(resp.read().decode("utf-8"))

    def test_games_manifest_range_and_traversal_protection(self) -> None:
        health = self._get_json("/api/v1/health")
        self.assertTrue(health["ok"])
        self.assertEqual(health["game_count"], 1)

        listing = self._get_json("/api/v1/games")
        self.assertEqual(len(listing["games"]), 1)
        g = listing["games"][0]
        self.assertEqual(g["name"], "Sample VN")
        self.assertEqual(g["primary_executable"], "game.exe")
        self.assertEqual(g["sparse_count"], 1)

        manifest = self._get_json(f"/api/v1/games/{g['id']}/manifest")
        by_path = {f["path"]: f for f in manifest["files"]}
        self.assertFalse(by_path["game.exe"]["sparse"])
        self.assertFalse(by_path["UnityPlayer.dll"]["sparse"])
        self.assertTrue(by_path["data/archive 01.xp3"]["sparse"])
        self.assertEqual(by_path["data/archive 01.xp3"]["size"], 4096)

        # Range request on large sparse file with space in name
        encoded = urllib.parse.quote("data/archive 01.xp3")
        req = urllib.request.Request(
            f"http://127.0.0.1:{self.port}/api/v1/games/{g['id']}/file/{encoded}",
            headers={"Range": "bytes=100-199"},
        )
        with urllib.request.urlopen(req) as resp:
            self.assertEqual(resp.status, 206)
            self.assertEqual(resp.headers["Content-Range"], "bytes 100-199/4096")
            self.assertEqual(resp.read(), bytes(range(100, 200)))

        # Non-ASCII Japanese filename download
        jp_encoded = urllib.parse.quote("data/日本語.txt")
        with urllib.request.urlopen(
            f"http://127.0.0.1:{self.port}/api/v1/games/{g['id']}/file/{jp_encoded}"
        ) as resp:
            self.assertEqual(resp.read().decode("utf-8"), "こんにちは")

        # Path traversal must be rejected with 404
        with self.assertRaises(urllib.error.HTTPError) as ctx:
            urllib.request.urlopen(
                f"http://127.0.0.1:{self.port}/api/v1/games/{g['id']}/file/..%2F..%2Fsecret.txt"
            )
        self.assertEqual(ctx.exception.code, 404)


class DiffComparePngTest(unittest.TestCase):
    def test_png_roundtrip_and_diff_metrics(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            p1 = root / "a.png"
            p2 = root / "b.png"
            diff = root / "diff.png"
            img_a = bytes([10, 20, 30] * (8 * 6))
            img_b = bytes([10, 20, 30] * (8 * 6))
            diff_compare.write_png_rgb(p1, 8, 6, img_a)
            diff_compare.write_png_rgb(p2, 8, 6, img_b)

            metrics = diff_compare.compare_pngs(p1, p2, diff)
            self.assertEqual(metrics["mean_abs_diff"], 0.0)
            self.assertEqual(metrics["psnr_db"], 99.9)
            self.assertEqual(metrics["changed_pixel_ratio"], 0.0)
            self.assertTrue(diff.is_file())


if __name__ == "__main__":
    unittest.main()
