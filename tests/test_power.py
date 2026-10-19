import unittest
from pathlib import Path

from esp32_remote.power import PowerOnCommandQueue, PowerReconciler, PowerState


ROOT = Path(__file__).resolve().parents[1]


class PowerReconcilerTests(unittest.TestCase):
    def test_unknown_state_suppresses_reconciliation(self):
        model = PowerReconciler()
        self.assertIsNone(model.request(PowerState.ON))

    def test_initial_observation_reconciles_explicit_request(self):
        model = PowerReconciler()
        model.request(PowerState.ON)
        self.assertEqual(model.observe(PowerState.OFF), PowerState.ON)


class PowerOnCommandQueueTests(unittest.TestCase):
    def test_releases_commands_ten_seconds_after_actual_on(self):
        queue = PowerOnCommandQueue()
        queue.observe(PowerState.OFF, 0)
        queue.set_desired(PowerState.ON, 100)
        self.assertTrue(queue.receive("shortcut_1:short", 200))
        queue.observe(PowerState.ON, 2000)
        self.assertTrue(queue.receive("shortcut_2:short", 11999))
        self.assertEqual(queue.release_ready(11999), [])
        self.assertEqual(
            queue.release_ready(12000),
            ["shortcut_1:short", "shortcut_2:short"],
        )
        self.assertFalse(queue.receive("home:short", 12000))

    def test_power_off_clears_the_queue(self):
        queue = PowerOnCommandQueue()
        queue.observe(PowerState.OFF, 0)
        queue.set_desired(PowerState.ON, 100)
        queue.receive("shortcut_2:short", 200)
        queue.set_desired(PowerState.OFF, 300)
        self.assertEqual(queue.release_ready(10_000), [])

    def test_on_during_shutdown_waits_for_off_then_on_again(self):
        queue = PowerOnCommandQueue()
        queue.observe(PowerState.ON, 0)
        queue.set_desired(PowerState.OFF, 100)
        queue.set_desired(PowerState.ON, 200, shutdown_in_flight=True)
        self.assertTrue(queue.receive("shortcut_2:short", 300))
        self.assertEqual(queue.release_ready(10_000), [])
        queue.observe(PowerState.OFF, 11_000)
        queue.observe(PowerState.ON, 13_000)
        self.assertEqual(queue.release_ready(22_999), [])
        self.assertEqual(queue.release_ready(23_000), ["shortcut_2:short"])

    def test_cancelled_shutdown_releases_without_an_off_observation(self):
        power = PowerReconciler(observed=PowerState.ON, desired=PowerState.ON)
        queue = PowerOnCommandQueue()
        queue.observe(PowerState.ON, 0)
        self.assertEqual(power.request(PowerState.OFF), PowerState.OFF)
        queue.set_desired(PowerState.OFF, 100)
        self.assertIsNone(power.request(PowerState.ON))
        queue.set_desired(
            PowerState.ON, 200, shutdown_in_flight=power.in_flight is PowerState.OFF
        )
        self.assertTrue(queue.receive("shortcut_3:short", 300))
        self.assertEqual(queue.release_ready(10_199), [])
        self.assertEqual(queue.release_ready(10_200), ["shortcut_3:short"])

    def test_repeated_on_does_not_restart_the_window(self):
        queue = PowerOnCommandQueue(delay_ms=5000)
        queue.observe(PowerState.OFF, 0)
        queue.set_desired(PowerState.ON, 100)
        queue.observe(PowerState.ON, 1000)
        queue.set_desired(PowerState.ON, 4000)
        self.assertFalse(queue.receive("home:short", 6000))


class PowerReconcilerAdditionalTests(unittest.TestCase):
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
