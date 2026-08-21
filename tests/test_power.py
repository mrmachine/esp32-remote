import unittest
from pathlib import Path

from esp32_remote.power import PowerReconciler, PowerState


ROOT = Path(__file__).resolve().parents[1]


class PowerReconcilerTests(unittest.TestCase):
    def test_unknown_state_suppresses_reconciliation(self):
        model = PowerReconciler()
        self.assertIsNone(model.request(PowerState.ON))

    def test_initial_observation_reconciles_explicit_request(self):
        model = PowerReconciler()
        model.request(PowerState.ON)
        self.assertEqual(model.observe(PowerState.OFF), PowerState.ON)

    def test_external_change_is_authoritative(self):
        model = PowerReconciler(observed=PowerState.ON, desired=PowerState.ON)
        self.assertIsNone(model.observe(PowerState.OFF))
        self.assertEqual(model.desired, PowerState.OFF)

    def test_desired_off_cancels_transmitted_wake(self):
        model = PowerReconciler(observed=PowerState.OFF, desired=PowerState.OFF)
        command = model.request(PowerState.ON)
        model.command_sent(command)
        self.assertIsNone(model.request(PowerState.OFF))
        self.assertIsNone(model.in_flight)
        self.assertEqual(model.desired, PowerState.OFF)

        firmware = (ROOT / "components/target_remote/target_remote.cpp").read_text()
        cancellation = firmware.index(
            "Cancelling transmitted Power On wake because desired Power changed to OFF"
        )
        self.assertLess(
            firmware.index("this->stop_wake_advertising_();", cancellation),
            firmware.index("this->clear_power_command_();", cancellation),
        )

    def test_opposing_on_waits_for_transmitted_power_off(self):
        model = PowerReconciler(observed=PowerState.ON, desired=PowerState.ON)
        command = model.request(PowerState.OFF)
        model.command_sent(command)
        self.assertIsNone(model.request(PowerState.ON))
        self.assertEqual(model.in_flight, PowerState.OFF)
        self.assertEqual(model.observe(PowerState.OFF), PowerState.ON)


if __name__ == "__main__":
    unittest.main()
