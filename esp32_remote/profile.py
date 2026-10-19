"""Versioned esp32-remote profile validation and privacy transformations."""

from __future__ import annotations

import copy
import json
import re
from pathlib import Path
from typing import Any

from .analysis import (
    AmbiguousWakeProgram,
    derive_action_program,
    group_advertisements,
    infer_wake_program,
)


PROFILE_VERSION = 1
_ID = re.compile(r"^[a-z][a-z0-9_-]{1,63}$")
_HEX = re.compile(r"^(?:[0-9A-Fa-f]{2})+$")
_MAC_VALUE = re.compile(r"(?:[0-9A-Fa-f]{2}:){5}[0-9A-Fa-f]{2}")
_PRIVATE_KEYS = {
    "address", "addresses", "api_encryption_key", "bond", "bonds",
    "credentials", "fallback_ap_password", "installation_id", "mac",
    "ota_password", "peer_address", "private", "secret", "secrets",
    "token", "wake_token", "wifi",
}


class ProfileError(ValueError):
    """Raised for an invalid public contract."""


def _require(condition: bool, path: str, message: str) -> None:
    if not condition:
        raise ProfileError(f"{path}: {message}")


def _validate_id(value: Any, path: str) -> None:
    _require(isinstance(value, str) and bool(_ID.fullmatch(value)), path, "invalid id")


def _validate_hex(value: Any, path: str) -> None:
    _require(isinstance(value, str) and bool(_HEX.fullmatch(value)), path, "expected even-length hex bytes")


def _validate_identity(identity: Any, path: str, *, require_name: bool) -> None:
    _require(isinstance(identity, dict), path, "must be an object")
    if require_name or "name" in identity:
        _require(
            isinstance(identity.get("name"), str) and bool(identity["name"].strip()),
            f"{path}.name", "required",
        )
    appearance = identity.get("appearance")
    if appearance is not None:
        _require(
            isinstance(appearance, int) and 0 <= appearance <= 0xFFFF,
            f"{path}.appearance", "must be 0-65535",
        )
    pnp = identity.get("pnp_id")
    if pnp is None:
        return
    _require(isinstance(pnp, dict), f"{path}.pnp_id", "must be an object")
    for field in ("vendor_id_source", "vendor_id", "product_id", "product_version"):
        _require(field in pnp, f"{path}.pnp_id.{field}", "required")
    _require(
        isinstance(pnp["vendor_id_source"], int) and pnp["vendor_id_source"] in {1, 2},
        f"{path}.pnp_id.vendor_id_source", "must be 1 (Bluetooth SIG) or 2 (USB-IF)",
    )
    for field in ("vendor_id", "product_id", "product_version"):
        _require(
            isinstance(pnp[field], int) and 0 <= pnp[field] <= 0xFFFF,
            f"{path}.pnp_id.{field}", "must be 0-65535",
        )


def _validate_pairing_signal(pairing: Any, path: str) -> None:
    _require(isinstance(pairing, dict), path, "must be an object")
    for field in ("manufacturer_data", "general_advertisement", "scan_response"):
        if field in pairing:
            _validate_hex(pairing[field], f"{path}.{field}")
    if "automatic_admission" in pairing:
        _require(
            pairing["automatic_admission"] in {"verified", "manual_only", "unresolved"},
            f"{path}.automatic_admission", "unsupported",
        )


def _validate_action(action: dict, path: str) -> None:
    _validate_id(action.get("id"), f"{path}.id")
    _require(isinstance(action.get("name"), str) and action["name"].strip(), f"{path}.name", "required")
    variants = action.get("variants")
    _require(isinstance(variants, list) and variants, f"{path}.variants", "must not be empty")
    seen: set[str] = set()
    for variant_index, variant in enumerate(variants):
        variant_path = f"{path}.variants[{variant_index}]"
        _validate_id(variant.get("id"), f"{variant_path}.id")
        _require(variant["id"] not in seen, f"{variant_path}.id", "duplicate variant")
        seen.add(variant["id"])
        _require(
            isinstance(variant.get("replay_duration_ms"), int)
            and 1 <= variant["replay_duration_ms"] <= 60_000,
            f"{variant_path}.replay_duration_ms", "must be 1-60000",
        )
        _require(variant.get("release", "implicit_zero") in {"implicit_zero", "explicit", "none"}, f"{variant_path}.release", "unsupported")
        repeat = variant.get("repeat")
        if repeat is not None:
            _require(isinstance(repeat, dict), f"{variant_path}.repeat", "must be an object")
            _require(repeat.get("mode") in {"none", "fixed", "while_held"}, f"{variant_path}.repeat.mode", "unsupported")
            if repeat.get("mode") != "none":
                _require(isinstance(repeat.get("interval_ms"), int) and repeat["interval_ms"] > 0, f"{variant_path}.repeat.interval_ms", "must be positive")
        events = variant.get("events")
        _require(isinstance(events, list) and events, f"{variant_path}.events", "must not be empty")
        last_at = -1
        for event_index, event in enumerate(events):
            event_path = f"{variant_path}.events[{event_index}]"
            _require(isinstance(event.get("at_ms"), int) and event["at_ms"] >= last_at, f"{event_path}.at_ms", "must be ordered")
            last_at = event["at_ms"]
            _require(event.get("report_type") in {"keyboard", "consumer", "raw"}, f"{event_path}.report_type", "unsupported")
            _require(isinstance(event.get("report_id"), int) and 0 <= event["report_id"] <= 255, f"{event_path}.report_id", "must be 0-255")
            _validate_hex(event.get("data"), f"{event_path}.data")


def validate_profile(profile: dict) -> dict:
    _require(isinstance(profile, dict), "$", "profile must be an object")
    _require(profile.get("schema_version") == PROFILE_VERSION, "$.schema_version", f"expected {PROFILE_VERSION}")
    kind = profile.get("kind")
    _require(kind in {"target", "input", "capture"}, "$.kind", "must be target, input or capture")
    _validate_id(profile.get("id"), "$.id")
    _require(isinstance(profile.get("name"), str) and profile["name"].strip(), "$.name", "required")

    if kind == "capture":
        _require(
            profile.get("capture_role", "target") in {"target", "control"},
            "$.capture_role", "must be target or control",
        )
        profiles = profile.get("profiles", [])
        _require(isinstance(profiles, list), "$.profiles", "must be a list")
        for child in profiles:
            validate_profile(child)
        advertisements = profile.get("advertisements", [])
        trials = profile.get("trials", [])
        _require(isinstance(advertisements, list), "$.advertisements", "must be a list")
        _require(isinstance(trials, list), "$.trials", "must be a list")
        has_raw_evidence = bool(advertisements) or bool(trials)
        _require(bool(profiles) or has_raw_evidence, "$", "capture contains no evidence")
        _require(isinstance(profile.get("bindings", []), list), "$.bindings", "must be a list")
        if "identity" in profile:
            _validate_identity(profile["identity"], "$.identity", require_name=False)
        return profile

    transport = profile.get("transport")
    _require(transport in {"ble_hid", "classic_hid", "ir"}, "$.transport", "unsupported")
    actions = profile.get("actions")
    _require(isinstance(actions, list) and actions, "$.actions", "must not be empty")
    action_ids: set[str] = set()
    for index, action in enumerate(actions):
        _validate_action(action, f"$.actions[{index}]")
        _require(action["id"] not in action_ids, f"$.actions[{index}].id", "duplicate action")
        action_ids.add(action["id"])
    action_order = profile.get("action_order")
    if action_order is not None:
        _require(isinstance(action_order, list), "$.action_order", "must be a list")
        _require(
            len(action_order) == len(action_ids) and set(action_order) == action_ids,
            "$.action_order", "must contain every action exactly once",
        )

    if kind == "target":
        _require(transport in {"ble_hid", "classic_hid"}, "$.transport", "target must use Bluetooth HID")
        identity = profile.get("identity")
        _validate_identity(identity, "$.identity", require_name=True)
        if "pairing" in profile:
            _validate_pairing_signal(profile["pairing"], "$.pairing")
        if transport == "ble_hid":
            _validate_hex(identity.get("hid_descriptor"), "$.identity.hid_descriptor")
        wake = profile.get("wake")
        if wake is not None:
            _require(isinstance(wake, dict), "$.wake", "must be an object")
            _require(wake.get("strategy") in {"static", "counter"}, "$.wake.strategy", "unsupported")
            if wake["strategy"] == "counter":
                counter = wake.get("counter")
                _require(isinstance(counter, dict), "$.wake.counter", "required")
                _require(counter.get("width") in {1, 2, 3, 4}, "$.wake.counter.width", "must be 1-4")
                _require(counter.get("byte_order") in {"big", "little"}, "$.wake.counter.byte_order", "unsupported")
            address_binding = wake.get("target_address_binding")
            if address_binding is not None:
                _require(isinstance(address_binding, dict), "$.wake.target_address_binding", "must be an object")
                _require(address_binding.get("width") == 6, "$.wake.target_address_binding.width", "must be 6")
                _require(address_binding.get("byte_order") == "reverse", "$.wake.target_address_binding.byte_order", "must be reverse")
                offset = address_binding.get("offset")
                _require(isinstance(offset, int) and offset >= 0, "$.wake.target_address_binding.offset", "must be non-negative")
                template = wake.get("template")
                _validate_hex(template, "$.wake.template")
                template_bytes = bytes.fromhex(template)
                _require(offset + 6 <= len(template_bytes), "$.wake.target_address_binding", "exceeds template")
                _require(template_bytes[offset:offset + 6] == bytes(6), "$.wake.target_address_binding", "template address placeholder must be zero")
                counter = wake.get("counter", {})
                counter_start = int(counter.get("offset", 0))
                counter_end = counter_start + int(counter.get("width", 0))
                _require(counter_end <= offset or counter_start >= offset + 6,
                         "$.wake.target_address_binding", "must not overlap counter")
        power = profile.get("power")
        _require(isinstance(power, dict), "$.power", "required")
        _require(power.get("observation") in {"connection", "advertisement", "unknown"}, "$.power.observation", "unsupported")
        delay = power.get("command_queue_after_on_ms", 10000)
        _require(
            isinstance(delay, int) and not isinstance(delay, bool) and 0 <= delay <= 60_000,
            "$.power.command_queue_after_on_ms", "must be 0-60000",
        )
    return profile


def load_profile(path: str | Path) -> dict:
    source = Path(path)
    try:
        value = json.loads(source.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise ProfileError(f"{source}: {error}") from error
    return validate_profile(value)


def validate_bindings(profiles: list[dict], bindings: list[dict]) -> list[dict]:
    profile_map = {profile["id"]: profile for profile in profiles}
    action_map = {
        profile["id"]: {
            action["id"]: {variant["id"] for variant in action["variants"]}
            for action in profile.get("actions", [])
        }
        for profile in profiles
    }
    command_types = {
        "target_action", "power_on", "power_off", "power_toggle",
        "select_target", "screen_shaker",
    }
    for index, binding in enumerate(bindings):
        path = f"bindings[{index}]"
        _require(isinstance(binding, dict), path, "must be an object")
        source = binding.get("source")
        command = binding.get("command")
        _require(isinstance(source, dict), f"{path}.source", "required")
        _require(isinstance(command, dict), f"{path}.command", "required")
        source_profile = source.get("profile")
        source_action = source.get("action")
        source_variant = source.get("variant")
        _require(source_profile in profile_map, f"{path}.source.profile", "unknown profile")
        _require(source_action in action_map[source_profile], f"{path}.source.action", "unknown action")
        _require(
            source_variant in action_map[source_profile][source_action],
            f"{path}.source.variant", "unknown variant",
        )
        command_type = command.get("type")
        _require(command_type in command_types, f"{path}.command.type", "unsupported")
        if command_type == "target_action":
            target = command.get("target")
            action = command.get("action")
            variant = command.get("variant")
            _require(target in profile_map, f"{path}.command.target", "unknown target")
            _require(profile_map[target]["kind"] == "target", f"{path}.command.target", "not a target")
            _require(action in action_map[target], f"{path}.command.action", "unknown action")
            _require(variant in action_map[target][action], f"{path}.command.variant", "unknown variant")
        if command_type == "select_target":
            target = command.get("target")
            _require(target in profile_map and profile_map[target]["kind"] == "target", f"{path}.command.target", "unknown target")
    return bindings


def _private_key(key: str) -> bool:
    lowered = key.lower()
    return lowered in _PRIVATE_KEYS or lowered.endswith(
        ("_address", "_addresses", "_bond", "_bonds", "_credential", "_credentials",
         "_password", "_secret", "_token")
    )


def _sanitise(value: Any) -> Any:
    if isinstance(value, list):
        return [_sanitise(item) for item in value]
    if not isinstance(value, dict):
        return value
    return {key: _sanitise(child) for key, child in value.items() if not _private_key(key)}


def _assert_shareable(value: Any, path: str = "$") -> None:
    if isinstance(value, dict):
        for key, child in value.items():
            if _private_key(key):
                raise ProfileError(f"{path}.{key}: private field survived sanitisation")
            _assert_shareable(child, f"{path}.{key}")
    elif isinstance(value, list):
        for index, child in enumerate(value):
            _assert_shareable(child, f"{path}[{index}]")
    elif isinstance(value, str) and _MAC_VALUE.search(value):
        raise ProfileError(f"{path}: Bluetooth/MAC address survived sanitisation")


def _capture_to_public_profile(capture: dict) -> dict:
    capture_role = capture.get("capture_role", "target")
    if capture_role not in {"target", "control"}:
        raise ProfileError("capture_role must be target or control")
    profile_kind = "input" if capture_role == "control" else "target"
    trials = capture.get("trials", [])
    grouped_trials: dict[tuple[str, str], list[dict]] = {}
    for trial in trials:
        key = (str(trial.get("label", "")), str(trial.get("variant", "short")))
        if not key[0]:
            continue
        grouped_trials.setdefault(key, []).append(trial)
    actions: dict[str, list[dict]] = {}
    mapped_control = profile_kind == "input" and isinstance(capture.get("mapping_target"), dict)
    prepared_known = bool(capture.get("known_profile_id"))
    minimum_trials = 1 if mapped_control or prepared_known else 3
    for (action_id, variant_id), evidence in grouped_trials.items():
        if len(evidence) < minimum_trials:
            continue
        program = derive_action_program(evidence, variant_id=variant_id)
        program.pop("capture_summary", None)
        program["name"] = variant_id.replace("_", " ").title()
        actions.setdefault(action_id, []).append(program)
    if not actions:
        raise ProfileError(
            f"capture needs at least {minimum_trials} stable trial(s) for one labelled action"
        )

    wake_public: dict | None = None
    advertisements = capture.get("advertisements", [])
    selected_wake_address = str(capture.get("wake_candidate_address", ""))
    by_address: dict[str, list[dict]] = {}
    for observation in advertisements if profile_kind == "target" else []:
        address = str(observation.get("address", ""))
        if address and (not selected_wake_address or address == selected_wake_address):
            by_address.setdefault(address, []).append(observation)
    wake_candidates = []
    for observations in by_address.values():
        try:
            presses = group_advertisements(observations)
            if len(presses) < 3:
                continue
            inferred = infer_wake_program(item["payload"] for item in presses)
            wake_candidates.append(inferred)
        except (ValueError, AmbiguousWakeProgram):
            continue
    if len(wake_candidates) == 1:
        inferred = wake_candidates[0]
        wake_public = {key: value for key, value in inferred.items() if key not in {"payload", "template"}}
        wake_public["requires_private_wake_material"] = True
    elif selected_wake_address and profile_kind == "target":
        raise ProfileError("selected wake advertiser is ambiguous or lacks three complete press trials")

    hid = capture.get("hid", {})
    descriptor = str(hid.get("descriptor", ""))
    if not _HEX.fullmatch(descriptor):
        raise ProfileError("capture does not contain a valid HID descriptor")
    known_profile_id = str(capture.get("known_profile_id") or "")
    profile_id = known_profile_id if profile_kind == "target" and known_profile_id else str(
        capture.get("id") or "captured_remote"
    )
    if not _ID.fullmatch(profile_id):
        profile_id = "captured_remote"
    captured_name = str(hid.get("name") or "Captured Bluetooth remote")
    profile_name = str(capture.get("name") or captured_name)
    if (
        capture.get("transport") == "classic_hid"
        and captured_name == "Classic Bluetooth HID remote"
        and profile_name.startswith("ESP32 ")
    ):
        captured_name = profile_name.removeprefix("ESP32 ").strip() or captured_name
    requested_order = [
        str(action_id) for action_id in capture.get("action_order", [])
        if str(action_id) in actions
    ]
    ordered_action_ids = requested_order + [
        action_id for action_id in actions if action_id not in requested_order
    ]
    captured_identity = capture.get("identity")
    if not isinstance(captured_identity, dict):
        captured_identity = {}
    safe_identity = {
        "name": profile_name if profile_kind == "target" else captured_name,
        "captured_name": captured_name,
        "hid_descriptor": descriptor.upper(),
    }
    for field in ("appearance", "manufacturer", "model", "firmware_revision"):
        if field in captured_identity:
            safe_identity[field] = copy.deepcopy(captured_identity[field])
    if "pnp_id" in captured_identity:
        safe_identity["pnp_id"] = copy.deepcopy(captured_identity["pnp_id"])

    result = {
        "schema_version": PROFILE_VERSION,
        "kind": profile_kind,
        "id": profile_id,
        "name": profile_name,
        "transport": "classic_hid" if capture.get("transport") == "classic_hid" else "ble_hid",
        "identity": safe_identity,
        "actions": [
            {"id": action_id, "name": action_id.replace("_", " ").title(), "variants": actions[action_id]}
            for action_id in ordered_action_ids
        ],
        "action_order": ordered_action_ids,
        "sanitised": True,
        "provenance": {"source": "private learner capture", "hardware_validated": False},
    }
    if profile_kind == "target":
        result["power"] = {
            "observation": "unknown",
            "command_queue_after_on_ms": 10000,
            "unknown_policy": "explicit_only",
        }
    else:
        mapping_target = capture.get("mapping_target", {})
        target_id = str(mapping_target.get("id") or "")
        if target_id and _ID.fullmatch(target_id):
            result["mapping_target"] = {
                "id": target_id,
                "name": str(mapping_target.get("name") or target_id),
            }
            result["suggested_bindings"] = [
                {
                    "source": {
                        "profile": profile_id,
                        "action": action_id,
                        "variant": variant["id"],
                    },
                    "command": {
                        "type": "target_action",
                        "target": target_id,
                        "action": action_id,
                        "variant": variant["id"],
                    },
                }
                for action_id, variants in actions.items()
                for variant in variants
            ]
    if wake_public is not None and profile_kind == "target":
        result["wake"] = wake_public
    validate_profile(result)
    return result


def sanitise_profile(profile: dict) -> dict:
    validate_profile(profile)
    if profile["kind"] == "capture":
        result = _capture_to_public_profile(profile)
        _assert_shareable(result)
        return result
    original_wake = profile.get("wake")
    had_private_wake_material = isinstance(original_wake, dict) and any(
        key.lower() in _PRIVATE_KEYS for key in original_wake
    )
    result = _sanitise(copy.deepcopy(profile))
    wake = result.get("wake")
    if isinstance(wake, dict):
        if had_private_wake_material:
            wake["requires_private_wake_material"] = True
        if "payload" in wake:
            wake.pop("payload")
            wake["requires_private_wake_material"] = True
        address_bound_public = (
            wake.get("requires_private_wake_material") is False
            and isinstance(wake.get("target_address_binding"), dict)
        )
        if "template" in wake and not address_bound_public:
            template = wake.pop("template")
            counter = wake.get("counter", {})
            offset = int(counter.get("offset", 0))
            width = int(counter.get("width", 0))
            raw = bytearray.fromhex(template)
            for index in range(len(raw)):
                if not offset <= index < offset + width:
                    raw[index] = 0
            wake["public_counter_template"] = raw.hex().upper()
            wake["requires_private_wake_material"] = True
    result["sanitised"] = True
    result["sanitised_fields"] = sorted(_PRIVATE_KEYS)
    _assert_shareable(result)
    return result
