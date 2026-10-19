import json
from pathlib import Path
import yaml

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import esp32_ble, esp32_ble_server
from esphome.components.esp32 import add_idf_sdkconfig_option
from esphome.const import CONF_ID
from esphome.core import CORE

CODEOWNERS = []
DEPENDENCIES = ["esp32_ble_server"]
AUTO_LOAD = ["target_remote"]

CONF_BLE_SERVER_ID = "ble_server_id"
CONF_KEYBOARD_REPORT_ID = "keyboard_report_id"
CONF_CONSUMER_REPORT_ID = "consumer_report_id"
CONF_MANUFACTURER_ID = "manufacturer_id"
CONF_MODEL_ID = "model_id"
CONF_SERIAL_NUMBER_ID = "serial_number_id"
CONF_FIRMWARE_REVISION_ID = "firmware_revision_id"
CONF_PNP_ID = "pnp_id"
CONF_HID_DESCRIPTOR_ID = "hid_descriptor_id"
CONF_REMOTE_NAME = "remote_name"
CONF_TAP_DURATION_MS = "tap_duration_ms"
CONF_WAKE_TOKEN = "wake_token"
CONF_PROFILE = "profile"
CONF_MANIFEST = "manifest"
CONF_PAIRING_PEER_ADDRESS = "pairing_peer_address"

esp32_remote_ns = cg.esphome_ns.namespace("esp32_remote")
ESP32Remote = esp32_remote_ns.class_("ESP32Remote", cg.Component)
ReportType = esp32_remote_ns.enum("ReportType")


def _profile_path(value):
    value = cv.string_strict(value)
    path = Path(CORE.relative_config_path(value))
    if not path.is_file():
        raise cv.Invalid(f"profile does not exist: {value}")
    try:
        profile = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise cv.Invalid(f"could not read profile {value}: {error}") from error
    if profile.get("schema_version") != 1 or profile.get("kind") != "target":
        raise cv.Invalid("profile must be an esp32-remote target profile with schema_version 1")
    if profile.get("transport") != "ble_hid":
        raise cv.Invalid("the current runtime supports BLE HID target profiles only")
    delay = profile.get("power", {}).get("command_queue_after_on_ms", 10000)
    if isinstance(delay, bool) or not isinstance(delay, int) or not 0 <= delay <= 60_000:
        raise cv.Invalid("profile power.command_queue_after_on_ms must be 0-60000")
    return value


def _manifest_path(value):
    value = cv.string_strict(value)
    path = Path(CORE.relative_config_path(value))
    if not path.is_file():
        raise cv.Invalid(f"runtime manifest does not exist: {value}")
    return value


CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(ESP32Remote),
        cv.GenerateID(esp32_ble.CONF_BLE_ID): cv.use_id(esp32_ble.ESP32BLE),
        cv.Required(CONF_BLE_SERVER_ID): cv.use_id(esp32_ble_server.BLEServer),
        cv.Required(CONF_KEYBOARD_REPORT_ID): cv.use_id(esp32_ble_server.BLECharacteristic),
        cv.Required(CONF_CONSUMER_REPORT_ID): cv.use_id(esp32_ble_server.BLECharacteristic),
        cv.Required(CONF_MANUFACTURER_ID): cv.use_id(esp32_ble_server.BLECharacteristic),
        cv.Required(CONF_MODEL_ID): cv.use_id(esp32_ble_server.BLECharacteristic),
        cv.Required(CONF_SERIAL_NUMBER_ID): cv.use_id(esp32_ble_server.BLECharacteristic),
        cv.Required(CONF_FIRMWARE_REVISION_ID): cv.use_id(esp32_ble_server.BLECharacteristic),
        cv.Required(CONF_PNP_ID): cv.use_id(esp32_ble_server.BLECharacteristic),
        cv.Required(CONF_HID_DESCRIPTOR_ID): cv.use_id(esp32_ble_server.BLECharacteristic),
        cv.Required(CONF_PROFILE): _profile_path,
        cv.Optional(CONF_MANIFEST): _manifest_path,
        cv.Optional(CONF_REMOTE_NAME, default="ESP32 REMOTE"): cv.All(cv.string_strict, cv.Length(min=1, max=24)),
        cv.Optional(CONF_TAP_DURATION_MS, default=100): cv.int_range(min=20, max=1000),
        cv.Optional(CONF_WAKE_TOKEN, default=[]): cv.All(
            cv.ensure_list(cv.hex_uint8_t), cv.Length(min=0, max=15)
        ),
        cv.Optional(CONF_PAIRING_PEER_ADDRESS): esp32_ble.bt_address,
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    ble = await cg.get_variable(config[esp32_ble.CONF_BLE_ID])
    server = await cg.get_variable(config[CONF_BLE_SERVER_ID])
    keyboard_report = await cg.get_variable(config[CONF_KEYBOARD_REPORT_ID])
    consumer_report = await cg.get_variable(config[CONF_CONSUMER_REPORT_ID])
    manufacturer = await cg.get_variable(config[CONF_MANUFACTURER_ID])
    model = await cg.get_variable(config[CONF_MODEL_ID])
    serial_number = await cg.get_variable(config[CONF_SERIAL_NUMBER_ID])
    firmware_revision = await cg.get_variable(config[CONF_FIRMWARE_REVISION_ID])
    pnp_id = await cg.get_variable(config[CONF_PNP_ID])
    hid_descriptor = await cg.get_variable(config[CONF_HID_DESCRIPTOR_ID])

    cg.add(var.set_ble(ble))
    cg.add(var.set_server(server))
    cg.add(var.set_keyboard_report(keyboard_report))
    cg.add(var.set_consumer_report(consumer_report))
    cg.add(var.set_identity_characteristics(manufacturer, model, serial_number,
                                            firmware_revision, pnp_id,
                                            hid_descriptor))
    cg.add(var.set_remote_name(config[CONF_REMOTE_NAME]))
    cg.add(var.set_tap_duration_ms(config[CONF_TAP_DURATION_MS]))
    if CONF_PAIRING_PEER_ADDRESS in config:
        octets = [
            int(part, 16)
            for part in config[CONF_PAIRING_PEER_ADDRESS].split(":")
        ]
        cg.add(var.set_pairing_peer_address(*octets))
    profile_path = Path(CORE.relative_config_path(config[CONF_PROFILE]))
    profile = json.loads(profile_path.read_text(encoding="utf-8"))
    cg.add(
        var.set_power_on_command_delay_ms(
            profile.get("power", {}).get("command_queue_after_on_ms", 10000)
        )
    )
    wake_token = config[CONF_WAKE_TOKEN]
    if not wake_token:
        wake_template = bytes.fromhex(profile.get("wake", {}).get("template", ""))
        if len(wake_template) == 16:
            wake_token = list(wake_template[1:])
    if len(wake_token) != 15:
        raise cv.Invalid(
            "the target profile must provide a 16-byte counter wake template "
            "or esp32_remote must provide a 15-byte wake_token"
        )
    cg.add(var.set_wake_token(wake_token))
    cg.add(var.set_profile_id(profile["id"]))
    cg.add(var.set_profile_name(profile["name"]))
    report_types = {
        "keyboard": ReportType.KEYBOARD,
        "consumer": ReportType.CONSUMER,
        "raw": ReportType.RAW,
    }
    for action in profile["actions"]:
        for variant in action["variants"]:
            action_id = f"{action['id']}:{variant['id']}"
            action_name = variant.get("name", action.get("name", action["id"]))
            for event in variant["events"]:
                data = list(bytes.fromhex(event["data"]))
                cg.add(
                    var.add_action_event(
                        action_id,
                        action_name,
                        variant["replay_duration_ms"],
                        event["at_ms"],
                        report_types[event["report_type"]],
                        event["report_id"],
                        data,
                    )
                )

    classic_input_enabled = False
    if CONF_MANIFEST in config:
        manifest_path = Path(CORE.relative_config_path(config[CONF_MANIFEST]))
        manifest = yaml.safe_load(manifest_path.read_text(encoding="utf-8"))
        input_profiles = {}
        for item in manifest.get("inputs", []):
            source = Path(item["profile"])
            if not source.is_absolute():
                source = manifest_path.parent / source
            input_profile = json.loads(source.read_text(encoding="utf-8"))
            input_profiles[input_profile["id"]] = input_profile
        bindings = manifest.get("bindings", [])
        if input_profiles:
            if len(input_profiles) > 1:
                raise cv.Invalid("the current Classic runtime supports one control profile per build")
            input_profile = next(iter(input_profiles.values()))
            if input_profile.get("transport") != "classic_hid":
                raise cv.Invalid("runtime input profiles must currently use Classic Bluetooth HID")
            classic_input_enabled = True
            cg.add(var.set_classic_input_name(input_profile["identity"]["captured_name"]))
            input_actions = {
                action["id"]: {
                    variant["id"]: variant for variant in action["variants"]
                }
                for action in input_profile["actions"]
            }
            for binding in bindings:
                source = binding.get("source", {})
                command = binding.get("command", {})
                if (
                    source.get("profile") != input_profile["id"]
                    or command.get("type") != "target_action"
                    or command.get("target") != profile["id"]
                ):
                    continue
                variant = input_actions[source["action"]][source["variant"]]
                nonzero = [
                    event
                    for event in variant["events"]
                    if any(bytes.fromhex(event["data"]))
                ]
                if not nonzero:
                    continue
                first = nonzero[0]
                matching_reports = [
                    event
                    for event in variant["events"]
                    if event["report_id"] == first["report_id"]
                    and event["report_type"] == first["report_type"]
                    and event["data"] != first["data"]
                ]
                release = matching_reports[-1] if matching_reports else None
                alternate = next(
                    (
                        event
                        for event in reversed(matching_reports[:-1])
                        if event["report_id"] == first["report_id"]
                        and event["report_type"] == first["report_type"]
                        and any(bytes.fromhex(event["data"]))
                    ),
                    None,
                )
                target_action = f"{command['action']}:{command['variant']}"
                cg.add(
                    var.add_input_binding(
                        input_profile["id"],
                        source["action"],
                        source["variant"],
                        report_types[first["report_type"]],
                        first["report_id"],
                        list(bytes.fromhex(first["data"])),
                        [] if alternate is None else list(bytes.fromhex(alternate["data"])),
                        [] if release is None else list(bytes.fromhex(release["data"])),
                        target_action,
                    )
                )

    # Runtime profile uploads may add a Classic HID controller after flashing.
    # These facilities and the GAP callback must therefore always be compiled
    # into the generic runtime, even when its build-time manifest has no input.
    add_idf_sdkconfig_option("CONFIG_BT_HID_ENABLED", True)
    add_idf_sdkconfig_option("CONFIG_BT_HID_HOST_ENABLED", True)
    esp32_ble.register_bt_gap_event_handler(ble, var)
    esp32_ble.register_gap_event_handler(ble, var)
    esp32_ble.register_gattc_event_handler(ble, var)
    esp32_ble.register_gatts_event_handler(ble, var)
    # Keep Bluedroid tracing disabled in runtime builds. Debug-level BTM and
    # L2CAP output can starve the shared A2DP task during HID reconnects.
