"""Packaging regression tests; no Android device required."""
import pathlib
import subprocess
import tempfile
import unittest
import zipfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
SCRIPT = ROOT / "tools/android_building.sh"


class RecoveryPackageTest(unittest.TestCase):
    def test_repeatable_package_preserves_binary(self):
        with tempfile.TemporaryDirectory(prefix="aroma test ") as temp:
            output = pathlib.Path(temp)
            binary = output / "aroma_filemanager"
            binary.write_bytes(b"test executable, not a device build\n")
            binary.chmod(0o755)
            for _ in range(2):
                subprocess.run(["bash", str(SCRIPT), str(ROOT), temp, "arm64-v8a"],
                               check=True, capture_output=True)
                self.assertTrue(binary.exists())
                with zipfile.ZipFile(output / "aromafm_arm64-v8a.zip") as archive:
                    base = "META-INF/com/google/android/"
                    self.assertEqual(archive.read(base + "update-binary"), binary.read_bytes())
                    self.assertTrue(archive.getinfo(base + "update-binary").external_attr >> 16 & 0o111)
                    self.assertIn(base + "updater-script", archive.namelist())
                    self.assertIn("assets/common/logo.png", archive.namelist())
            self.assertFalse(list(output.glob(".aromafm-zip.*")))

    def test_missing_binary_fails(self):
        with tempfile.TemporaryDirectory() as temp:
            result = subprocess.run(["bash", str(SCRIPT), str(ROOT), temp, "test"],
                                    capture_output=True)
            self.assertNotEqual(result.returncode, 0)
            self.assertFalse(list(pathlib.Path(temp).glob("*.zip")))

    def test_invalid_label_fails(self):
        result = subprocess.run(["bash", str(SCRIPT), str(ROOT), "/tmp", "../invalid"],
                                capture_output=True)
        self.assertEqual(result.returncode, 2)


if __name__ == "__main__":
    unittest.main()
