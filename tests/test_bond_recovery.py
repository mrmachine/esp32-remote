import subprocess
import tempfile
import unittest
from pathlib import Path
from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


class RecoveryTests(unittest.TestCase):
    def test_mode_exit_does_not_delete_bluetooth_bonds(self):
        source = (ROOT / 'components/esp32_remote_config/esp32_remote_config.cpp').read_text()
        branch = function(source, 'else if (std::strcmp(action, "mode-bridge") == 0)')
        self.assertNotIn('clear_target_ble_bonds_for_bridge_', branch)
        self.assertNotIn('esp_ble_remove_bond_device', branch)
