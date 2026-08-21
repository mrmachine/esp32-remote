import unittest

from esp32_remote.analysis import (
    AmbiguousWakeProgram,
    derive_action_program,
    group_advertisements,
    infer_wake_program,
    rank_wake_advertisers,
    summarise_trials,
)


class WakeAnalysisTests(unittest.TestCase):
    def test_static_payload(self):
        self.assertEqual(
            infer_wake_program(["AABB", "AABB", "AABB"]),
            {"strategy": "static", "payload": "AABB"},
        )

    def test_one_byte_counter_wraps(self):
        result = infer_wake_program(["FEAABB", "FFAABB", "00AABB", "01AABB"])
        self.assertEqual(result["counter"]["offset"], 0)
        self.assertEqual(result["counter"]["width"], 1)
        self.assertEqual(result["counter"]["step"], 1)
        self.assertEqual(result["template"], "00AABB")

    def test_counter_may_repeat_during_advertising_dwell(self):
        result = infer_wake_program(
            ["2EAABB", "2EAABB", "2EAABB", "2FAABB", "2FAABB"]
        )
        self.assertEqual(result["strategy"], "counter")
        self.assertEqual(result["counter"]["offset"], 0)
        self.assertEqual(result["counter"]["step"], 1)
        self.assertEqual(result["counter"]["last_observed"], 0x2F)

    def test_little_endian_multibyte_counter(self):
        result = infer_wake_program(["FE00AA", "FF00AA", "0001AA", "0101AA"])
        self.assertEqual(result["counter"]["byte_order"], "little")
        self.assertEqual(result["counter"]["width"], 2)

    def test_rejects_inconsistent_changes(self):
        with self.assertRaises(AmbiguousWakeProgram):
            infer_wake_program(["01AABB", "02AABC", "03AABD"])

    def test_groups_duplicate_advertisements_by_explicit_press(self):
        grouped = group_advertisements(
            [
                {"press_id": 1, "at_ms": 10, "payload": "01AA"},
                {"press_id": 1, "at_ms": 30, "payload": "01AA"},
                {"press_id": 2, "at_ms": 90, "payload": "02AA"},
            ]
        )
        self.assertEqual([item["payload"] for item in grouped], ["01AA", "02AA"])
        self.assertEqual(grouped[0]["advertisement_count"], 2)

    def test_prefers_complete_packet_over_short_scan_response(self):
        grouped = group_advertisements(
            [
                {"press_id": 1, "at_ms": 10, "payload": "2EAABB", "duplicate_count": 12},
                {"press_id": 1, "at_ms": 20, "payload": "2EAABBCC", "duplicate_count": 3},
                {"press_id": 2, "at_ms": 30, "payload": "2FAABBCC", "duplicate_count": 4},
            ]
        )
        self.assertEqual([item["payload"] for item in grouped], ["2EAABBCC", "2FAABBCC"])
        self.assertEqual(grouped[0]["advertisement_count"], 3)

    def test_power_advertiser_is_selected_over_unnamed_background_devices(self):
        observations = []
        for press_id in range(1, 11):
            observations.extend(
                {"press_id": press_id, "address": "AA:BB:CC:DD:EE:01", "payload": "01AA"}
                for _ in range(4)
            )
            observations.append(
                {"press_id": press_id, "address": "AA:BB:CC:DD:EE:99", "payload": "FFFF"}
            )
        candidates = rank_wake_advertisers(
            observations,
            completed_presses=10,
            background_counts={"AA:BB:CC:DD:EE:01": 0, "AA:BB:CC:DD:EE:99": 120},
        )
        self.assertEqual(candidates[0]["address"], "AA:BB:CC:DD:EE:01")
        self.assertTrue(candidates[0]["selected"])
        self.assertFalse(candidates[1]["selected"])

    def test_equally_correlated_advertisers_remain_ambiguous(self):
        observations = [
            {"press_id": press_id, "address": address, "payload": "01AA"}
            for press_id in range(1, 11)
            for address in ("AA:BB:CC:DD:EE:01", "AA:BB:CC:DD:EE:02")
        ]
        candidates = rank_wake_advertisers(observations, completed_presses=10)
        self.assertFalse(any(candidate["selected"] for candidate in candidates))

    def test_dense_power_burst_beats_continuous_low_rate_advertiser(self):
        observations = []
        for press_id in range(1, 11):
            observations.append(
                {
                    "press_id": press_id,
                    "address": "60:68:32:8B:51:9A",
                    "payload": "01AA",
                    "duplicate_count": 20,
                }
            )
            observations.append(
                {
                    "press_id": press_id,
                    "address": "4D:EA:C7:00:36:64",
                    "payload": "FFFF",
                    "duplicate_count": 2,
                }
            )
        candidates = rank_wake_advertisers(observations, completed_presses=10)
        self.assertEqual(candidates[0]["advertisement_count"], 200)
        self.assertEqual(candidates[1]["advertisement_count"], 20)
        self.assertTrue(candidates[0]["selected"])


class ActionAnalysisTests(unittest.TestCase):
    @staticmethod
    def trial(duration, data="0100", extra=None):
        events = [{"at_ms": 0, "report_type": "consumer", "report_id": 2, "data": data}]
        if extra:
            events.extend(extra)
        return {"duration_ms": duration, "events": events}

    def test_summary_uses_median_but_retains_mean(self):
        result = summarise_trials([self.trial(95), self.trial(100), self.trial(500)])
        self.assertEqual(result["median_ms"], 100)
        self.assertAlmostEqual(result["mean_ms"], 231.67, places=2)
        self.assertEqual(result["replay_duration_ms"], 100)

    def test_complete_long_sequence_is_preserved(self):
        alternate = [{"at_ms": 900, "report_type": "consumer", "report_id": 2, "data": "0200"}]
        trials = [self.trial(1480, extra=alternate), self.trial(1500, extra=alternate), self.trial(1530, extra=alternate)]
        result = derive_action_program(trials, variant_id="long")
        self.assertEqual(result["replay_duration_ms"], 1500)
        self.assertEqual([event["data"] for event in result["events"]], ["0100", "0200"])

    def test_unstable_report_shapes_are_not_cloneable(self):
        with self.assertRaisesRegex(ValueError, "not stable"):
            derive_action_program(
                [self.trial(90), self.trial(100, "0200"), self.trial(110)],
                variant_id="short",
            )


if __name__ == "__main__":
    unittest.main()
