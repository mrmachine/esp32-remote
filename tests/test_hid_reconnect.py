import unittest
from pathlib import Path

from tests.recovery_helpers import function

ROOT = Path(__file__).resolve().parents[1]


class HidReconnectTests(unittest.TestCase):
    def test_idle_listener_does_not_originate_competing_hid_open(self):
        source = (ROOT / 'components/esp32_remote/esp32_remote.cpp').read_text()
        service = function(source, 'void ESP32Remote::service_classic_input_(')
        # Explicit discovery may dial a selected peer. Normal operation must
        # let the bonded remote initiate its channels without a competing open.
        idle = service.split('if (!this->classic_input_discovery_requested_)')[0]
        helper = 'void ESP32Remote::service_classic_input_reconnect_('
        if 'this->service_classic_input_reconnect_();' in idle and helper in source:
            idle += function(source, helper)
        self.assertNotIn('esp_hidh_dev_open(', idle,
                         'Idle polling can collide with the remote opening its HID channels')
        self.assertIn('esp_hidh_dev_open(', service,
                      'Explicit discovery must still be able to pair a selected remote')
