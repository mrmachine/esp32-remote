import copy
import json
import tempfile
import unittest
from pathlib import Path

from esp32_remote.generator import BuildBudgetError, enforce_build_budget
from esp32_remote.profile import ProfileError, load_profile, sanitise_profile, validate_profile


ROOT = Path(__file__).resolve().parents[1]


class ProfileTests(unittest.TestCase):
    def setUp(self):
        self.profile = json.loads(
            (ROOT / "profiles/xgimi-titan-noir.profile.json").read_text()
        )

    def test_golden_profile_validates(self):
        validated = validate_profile(self.profile)
        self.assertEqual(validated["id"], "xgimi_titan_noir")
        self.assertEqual(validated["identity"]["pnp_id"]["vendor_id"], 0x000D)
        self.assertEqual(validated["identity"]["pnp_id"]["product_id"], 0x3843)
        self.assertEqual(validated["wake"]["target_address_binding"]["offset"], 1)
        self.assertEqual(validated["pairing"]["automatic_admission"], "unresolved")
        self.assertEqual(validated["power"]["command_queue_after_on_ms"], 10000)
        self.assertEqual(
            validated["pairing"]["general_advertisement"],
            "0201050303121809FF0D00383802000001",
        )
        self.assertEqual(
            validated["pairing"]["sequence"]["first_observed_fallback_ms"], 1949
        )

    def test_incomplete_pnp_identity_is_rejected(self):
        invalid = copy.deepcopy(self.profile)
        invalid["identity"]["pnp_id"].pop("product_version")
        with self.assertRaisesRegex(ProfileError, "pnp_id.product_version.*required"):
            validate_profile(invalid)

    def test_duplicate_action_is_rejected(self):
        invalid = copy.deepcopy(self.profile)
        invalid["actions"].append(copy.deepcopy(invalid["actions"][0]))
        with self.assertRaisesRegex(ProfileError, "duplicate action"):
            validate_profile(invalid)

    def test_power_on_command_queue_delay_is_bounded(self):
        for value in (-1, 60_001, True):
            invalid = copy.deepcopy(self.profile)
            invalid["power"]["command_queue_after_on_ms"] = value
            with self.assertRaisesRegex(ProfileError, "command_queue_after_on_ms"):
                validate_profile(invalid)

        compatible = copy.deepcopy(self.profile)
        compatible["power"].pop("command_queue_after_on_ms")
        self.assertEqual(validate_profile(compatible)["id"], "xgimi_titan_noir")

    def test_action_order_must_match_actions(self):
        invalid = copy.deepcopy(self.profile)
        invalid["action_order"] = invalid["action_order"][:-1]
        with self.assertRaisesRegex(ProfileError, "contain every action exactly once"):
            validate_profile(invalid)

    def test_sanitise_retains_public_address_bound_wake_template(self):
        result = sanitise_profile(self.profile)
        encoded = json.dumps(result).lower()
        self.assertNotIn("secret_ref", encoded)
        self.assertNotIn("private", result["wake"])
        self.assertFalse(result["wake"]["requires_private_wake_material"])
        self.assertEqual(result["wake"]["template"], "00000000000000FFFFFF3043524B544D")

    def test_target_address_binding_requires_zero_placeholder(self):
        invalid = copy.deepcopy(self.profile)
        invalid["wake"]["template"] = "00AA151CB7B3F8FFFFFF3043524B544D"
        with self.assertRaisesRegex(ProfileError, "address placeholder must be zero"):
            validate_profile(invalid)

    def test_sanitise_rejects_address_hidden_in_a_free_text_field(self):
        private = copy.deepcopy(self.profile)
        private["notes"] = "paired peer AA:BB:CC:DD:EE:FF"
        with self.assertRaisesRegex(ProfileError, "address survived"):
            sanitise_profile(private)

    def test_loader_rejects_invalid_json(self):
        with tempfile.TemporaryDirectory() as folder:
            source = Path(folder) / "bad.json"
            source.write_text("not json")
            with self.assertRaises(ProfileError):
                load_profile(source)

    def test_empty_capture_is_rejected(self):
        capture = {
            "schema_version": 1,
            "kind": "capture",
            "id": "empty_capture",
            "name": "Empty capture",
            "capture_role": "control",
            "advertisements": [],
            "trials": [],
        }
        with self.assertRaisesRegex(ProfileError, "capture contains no evidence"):
            validate_profile(capture)

    def test_private_capture_sanitises_to_shareable_target(self):
        capture = {
            "schema_version": 1,
            "kind": "capture",
            "id": "private_capture",
            "name": "Private capture",
            "private": True,
            "wake_candidate_address": "AA:BB:CC:DD:EE:FF",
            "identity": {
                "name": "Test Remote",
                "appearance": 0x03C0,
                "manufacturer": "Example manufacturer",
                "model": "Example model",
                "serial_number": "private-device-serial",
                "firmware_revision": "1.2.3",
                "pnp_id": {
                    "vendor_id_source": 2,
                    "vendor_id": 0x000D,
                    "product_id": 0x3843,
                    "product_version": 3,
                },
            },
            "hid": {"name": "Test Remote", "descriptor": "0501"},
            "advertisements": [
                {"press_id": press, "at_ms": press * 100, "address": "AA:BB:CC:DD:EE:FF", "payload": f"{press:02X}AABB"}
                for press in range(1, 4)
            ] + [
                {"press_id": press, "at_ms": press * 100 + 1, "address": "11:22:33:44:55:66", "payload": "DEADBEEF"}
                for press in range(1, 4)
            ],
            "trials": [
                {
                    "label": "home",
                    "variant": "short",
                    "duration_ms": duration,
                    "events": [{"at_ms": 0, "report_type": "keyboard", "report_id": 1, "data": "00004A0000000000"}],
                }
                for duration in (95, 100, 105)
            ],
        }
        result = sanitise_profile(capture)
        self.assertEqual(result["kind"], "target")
        self.assertEqual(result["actions"][0]["variants"][0]["replay_duration_ms"], 100)
        self.assertNotIn("AA:BB", json.dumps(result))
        self.assertNotIn("11:22", json.dumps(result))
        self.assertTrue(result["wake"]["requires_private_wake_material"])
        self.assertEqual(result["identity"]["appearance"], 0x03C0)
        self.assertEqual(result["identity"]["pnp_id"]["product_id"], 0x3843)
        self.assertEqual(result["identity"]["manufacturer"], "Example manufacturer")
        self.assertEqual(result["identity"]["firmware_revision"], "1.2.3")
        self.assertEqual(result["power"]["command_queue_after_on_ms"], 10000)
        self.assertNotIn("serial_number", result["identity"])

        capture["capture_role"] = "control"
        capture["id"] = "esp32_nvidia_shield"
        capture["name"] = "ESP32 NVIDIA Shield"
        control = sanitise_profile(capture)
        self.assertEqual(control["kind"], "input")
        self.assertEqual(control["id"], "esp32_nvidia_shield")
        self.assertEqual(control["identity"]["captured_name"], "Test Remote")
        self.assertNotIn("power", control)
        self.assertNotIn("wake", control)

        capture["transport"] = "classic_hid"
        capture["trials"] = capture["trials"][:1]
        capture["mapping_target"] = {
            "id": "xgimi_titan_noir",
            "name": "XGIMI Titan Noir",
            "actions": ["home"],
        }
        mapped = sanitise_profile(capture)
        self.assertEqual(mapped["transport"], "classic_hid")
        self.assertEqual(mapped["mapping_target"]["id"], "xgimi_titan_noir")
        self.assertEqual(mapped["suggested_bindings"][0]["source"]["action"], "home")
        self.assertEqual(mapped["suggested_bindings"][0]["command"]["action"], "home")

        capture["hid"]["name"] = "Classic Bluetooth HID remote"
        capture["name"] = "ESP32 Harmony Keyboard"
        named = sanitise_profile(capture)
        self.assertEqual(named["identity"]["captured_name"], "Harmony Keyboard")

        power_trial = copy.deepcopy(capture["trials"][0])
        power_trial["label"] = "power"
        power_trial["events"][0]["data"] = "00007F0000000000"
        capture["trials"] = [capture["trials"][0], power_trial]
        capture["action_order"] = ["power", "home"]
        ordered = sanitise_profile(capture)
        self.assertEqual(ordered["action_order"], ["power", "home"])
        self.assertEqual([action["id"] for action in ordered["actions"]], ["power", "home"])


class BuildBudgetTests(unittest.TestCase):
    def test_ignores_bootloader_free_space_and_accepts_ota_margin(self):
        enforce_build_budget(
            "Bootloader binary size 0x6620 bytes. 0x9e0 bytes (9%) free.\n"
            "runtime.bin binary size 0x17dc80 bytes. 0x42380 bytes (15%) free.\n"
            "IRAM 89.95%\nDRAM 76.2%\n"
        )

    def test_rejects_tight_ota_partition(self):
        with self.assertRaises(BuildBudgetError):
            enforce_build_budget("runtime.bin binary size 0 bytes. (8%) free")

    def test_rejects_static_memory_over_limit(self):
        with self.assertRaises(BuildBudgetError):
            enforce_build_budget("runtime.bin binary size 0 bytes. (15%) free\nIRAM 93.1%")


if __name__ == "__main__":
    unittest.main()
