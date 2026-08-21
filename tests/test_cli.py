import io
import json
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path
from unittest.mock import patch

from esp32_remote.cli import main
from esp32_remote.generator import FIRMWARE


ROOT = Path(__file__).resolve().parents[1]
PROFILE = ROOT / "profiles/xgimi-titan-noir.profile.json"


class CliTests(unittest.TestCase):
    def test_profile_validate_reports_the_profile(self):
        stdout = io.StringIO()
        with redirect_stdout(stdout):
            self.assertEqual(main(["profile", "validate", str(PROFILE)]), 0)
        self.assertEqual(stdout.getvalue().strip(), "valid target profile: xgimi_titan_noir")

    def test_profile_sanitise_writes_shareable_json(self):
        profile = json.loads(PROFILE.read_text())
        profile["private"] = {"address": "00:11:22:33:44:55"}
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder) / "private.json"
            output = Path(folder) / "public.json"
            source.write_text(json.dumps(profile))
            self.assertEqual(main([
                "profile", "sanitise", str(source), "--output", str(output)
            ]), 0)
            sanitised = json.loads(output.read_text())
            self.assertNotIn("private", sanitised)
            self.assertEqual(sanitised["id"], "xgimi_titan_noir")

    def test_firmware_build_uses_the_combined_image(self):
        with patch("esp32_remote.cli.generated_web_ui") as web_ui, patch(
            "esp32_remote.cli.run_esphome"
        ) as run:
            self.assertEqual(main(["firmware", "build"]), 0)
        web_ui.assert_called_once_with()
        run.assert_called_once_with(FIRMWARE, "compile", [])

    def test_firmware_flash_passes_the_serial_device(self):
        with patch("esp32_remote.cli.generated_web_ui") as web_ui, patch(
            "esp32_remote.cli.run_esphome"
        ) as run:
            self.assertEqual(main([
                "firmware", "flash", "--device", "/dev/ttyUSB0"
            ]), 0)
        web_ui.assert_called_once_with()
        run.assert_called_once_with(
            FIRMWARE, "run", ["--device", "/dev/ttyUSB0"]
        )


if __name__ == "__main__":
    unittest.main()
