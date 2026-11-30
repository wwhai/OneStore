import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

from onepkg_format import read_package


class OfflineLcdImageTests(unittest.TestCase):
    def test_prepared_store_matches_repository_packages(self):
        with tempfile.TemporaryDirectory() as temporary:
            store = Path(temporary) / "store"
            command = [sys.executable, str(ROOT / "examples" /
                       "offline_lcd_demo" / "prepare_store.py"), str(store)]
            result = subprocess.run(command, capture_output=True, text=True, check=False)
            self.assertEqual(result.returncode, 0, result.stderr)
            index = json.loads((store / "repository" / "index.json").read_text(
                encoding="utf-8"))
            ids = {app["id"] for app in index["apps"]}
            self.assertEqual(ids, {
                "demo-hello", "demo-stopwatch", "demo-serial-text",
                "demo-snake", "demo-climb", "demo-voltage",
            })
            for app_id in ids:
                package = store / "repository" / "apps" / app_id / f"{app_id}.onepkg"
                for name, content in read_package(package):
                    self.assertEqual((store / "apps" / app_id / name).read_bytes(), content)

    def test_existing_destination_is_not_overwritten(self):
        with tempfile.TemporaryDirectory() as temporary:
            store = Path(temporary) / "store"
            store.mkdir()
            sentinel = store / "keep.txt"
            sentinel.write_text("keep", encoding="utf-8")
            command = [sys.executable, str(ROOT / "examples" /
                       "offline_lcd_demo" / "prepare_store.py"), str(store)]
            result = subprocess.run(command, capture_output=True, text=True, check=False)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("already exists", result.stderr)
            self.assertEqual(sentinel.read_text(encoding="utf-8"), "keep")

    def test_destination_inside_app_sources_is_rejected(self):
        destination = ROOT / "apps" / "offline-lcd-preparation-test"
        self.assertFalse(destination.exists())
        command = [sys.executable, str(ROOT / "examples" /
                   "offline_lcd_demo" / "prepare_store.py"), str(destination)]
        result = subprocess.run(command, capture_output=True, text=True, check=False)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("must not overlap", result.stderr)
        self.assertFalse(destination.exists())


if __name__ == "__main__":
    unittest.main()
