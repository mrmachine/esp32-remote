import json
from pathlib import Path

from esphome import pins
import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import esp32_ble, esp32_ble_tracker, socket
from esphome.components.esp32 import add_idf_sdkconfig_option
from esphome.const import CONF_ID, CONF_PASSWORD, CONF_USERNAME
from esphome.core import CORE

CODEOWNERS = []
DEPENDENCIES = ["esp32_ble_tracker", "wifi"]
AUTO_LOAD = ["socket"]

CONF_HTTP_PORT = "http_port"
CONF_CONFIRMATION_BUTTON_PIN = "confirmation_button_pin"
CONF_KNOWN_PROFILES = "known_profiles"
CONF_KNOWN_XGIMI_WAKE_TOKEN = "known_xgimi_wake_token"
CONF_TARGET_DEVICE_ADDRESS = "target_device_address"


def _known_profile_path(value):
    value = cv.string_strict(value)
    path = Path(CORE.relative_config_path(value))
    if not path.is_file():
        raise cv.Invalid(f"known profile does not exist: {value}")
    try:
        profile = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        raise cv.Invalid(f"could not read known profile {value}: {error}") from error
    if (
        profile.get("schema_version") != 1
        or profile.get("kind") != "target"
        or profile.get("transport") != "ble_hid"
    ):
        raise cv.Invalid("known learner profiles must be schema-version 1 BLE HID targets")
    action_ids = [action.get("id") for action in profile.get("actions", [])]
    order = profile.get("action_order", action_ids)
    if len(order) != len(action_ids) or set(order) != set(action_ids):
        raise cv.Invalid("known profile action_order must contain every action exactly once")
    return value

learner_ns = cg.esphome_ns.namespace("esp32_remote_config")
ESP32RemoteConfig = learner_ns.class_(
    "ESP32RemoteConfig", cg.Component, esp32_ble_tracker.ESPBTDeviceListener
)

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(ESP32RemoteConfig),
            cv.GenerateID(esp32_ble.CONF_BLE_ID): cv.use_id(esp32_ble.ESP32BLE),
            cv.GenerateID(esp32_ble_tracker.CONF_ESP32_BLE_ID): cv.use_id(
                esp32_ble_tracker.ESP32BLETracker
            ),
            cv.Optional(CONF_HTTP_PORT, default=80): cv.port,
            cv.Optional(CONF_USERNAME, default="esp32_remote"): cv.string_strict,
            cv.Optional(CONF_PASSWORD, default=""): cv.string_strict,
            cv.Required(CONF_CONFIRMATION_BUTTON_PIN): pins.gpio_input_pin_schema,
            cv.Optional(CONF_KNOWN_PROFILES, default=[]): cv.ensure_list(
                _known_profile_path
            ),
            cv.Optional(CONF_KNOWN_XGIMI_WAKE_TOKEN, default=[]): cv.All(
                cv.ensure_list(cv.hex_uint8_t), cv.Length(min=0, max=15)
            ),
            cv.Optional(CONF_TARGET_DEVICE_ADDRESS): esp32_ble.bt_address,
        }
    ).extend(cv.COMPONENT_SCHEMA),
    socket.consume_sockets(2, "esp32_remote_config_http"),
    socket.consume_sockets(1, "esp32_remote_config_http", socket.SocketType.TCP_LISTEN),
)


async def to_code(config):
    add_idf_sdkconfig_option("CONFIG_BT_HID_ENABLED", True)
    add_idf_sdkconfig_option("CONFIG_BT_HID_HOST_ENABLED", True)
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await esp32_ble_tracker.register_ble_device(var, config)
    ble = await cg.get_variable(config[esp32_ble.CONF_BLE_ID])
    tracker = await cg.get_variable(config[esp32_ble_tracker.CONF_ESP32_BLE_ID])
    cg.add(var.set_ble(ble))
    cg.add(var.set_tracker(tracker))
    cg.add(var.set_http_port(config[CONF_HTTP_PORT]))
    cg.add(var.set_http_credentials(config[CONF_USERNAME], config[CONF_PASSWORD]))
    pin = await cg.gpio_pin_expression(config[CONF_CONFIRMATION_BUTTON_PIN])
    cg.add(var.set_confirmation_button_pin(pin))
    if config[CONF_KNOWN_XGIMI_WAKE_TOKEN]:
        cg.add(var.set_known_xgimi_wake_token(config[CONF_KNOWN_XGIMI_WAKE_TOKEN]))
    if CONF_TARGET_DEVICE_ADDRESS in config:
        octets = [
            int(part, 16)
            for part in config[CONF_TARGET_DEVICE_ADDRESS].split(":")
        ]
        cg.add(var.set_target_device_address(*octets))
    for profile_value in config[CONF_KNOWN_PROFILES]:
        profile_path = Path(CORE.relative_config_path(profile_value))
        profile = json.loads(profile_path.read_text(encoding="utf-8"))
        identity = profile["identity"]
        wake = profile.get("wake", {})
        counter = wake.get("counter", {})
        pnp_id = identity.get("pnp_id", {})
        profile_id = profile["id"]
        actions = {action["id"]: action for action in profile["actions"]}
        ordered_actions = [
            actions[action_id] for action_id in profile.get("action_order", actions)
        ]
        prepared_trials = []
        for action in ordered_actions:
            variants = {variant["id"]: variant for variant in action["variants"]}
            short = variants["short"]
            for variant_id in ("short", "long"):
                explicit = variants.get(variant_id)
                source = explicit or short
                duration_ms = source["replay_duration_ms"] if explicit else 1500
                events = [
                    {
                        "at_ms": event["at_ms"],
                        "report_type": event["report_type"],
                        "report_id": event["report_id"],
                        "map_index": 0,
                        "data": event["data"],
                    }
                    for event in source["events"]
                ]
                final_event = source["events"][-1]
                final_data = bytes.fromhex(final_event["data"])
                if any(final_data):
                    events.append(
                        {
                            "at_ms": duration_ms,
                            "report_type": final_event["report_type"],
                            "report_id": final_event["report_id"],
                            "map_index": 0,
                            "data": "00" * len(final_data),
                        }
                    )
                prepared_trials.append(
                    {
                        "label": action["id"],
                        "variant": variant_id,
                        "duration_ms": duration_ms,
                        "events": events,
                    }
                )
        cg.add(
            var.add_known_profile(
                json.dumps(profile, separators=(",", ":")),
                profile_id,
                profile["name"],
                identity.get("captured_name", ""),
                identity.get("hid_descriptor", ""),
                identity.get("manufacturer", ""),
                identity.get("model", identity.get("name", "")),
                identity.get("serial_number", ""),
                identity.get("firmware_revision", ""),
                identity.get("appearance", 0),
                pnp_id.get("vendor_id_source", 2),
                pnp_id.get("vendor_id", 0),
                pnp_id.get("product_id", 0),
                pnp_id.get("product_version", 0),
                wake.get("advertised_name", identity.get("captured_name", "")),
                wake.get("company_id", 0),
                wake.get("template", ""),
                counter.get("offset", 0),
                counter.get("width", 0),
                counter.get("byte_order", "big") == "little",
                counter.get("step", 1),
                counter.get("last_observed", 0),
                wake.get("dwell_ms", 1500),
                wake.get("off_air_gap_ms", 500),
                "[]",
                0,
            )
        )
        for action in ordered_actions:
            short = next(
                variant for variant in action["variants"] if variant["id"] == "short"
            )
            first_report = next(
                event for event in short["events"] if any(bytes.fromhex(event["data"]))
            )
            cg.add(
                var.add_known_action(
                    profile_id,
                    action["id"],
                    first_report["report_type"],
                    first_report["report_id"],
                    first_report["data"],
                )
            )
    esp32_ble.register_gattc_event_handler(ble, var)
    esp32_ble.register_bt_gap_event_handler(ble, var)
    esp32_ble.register_bt_logger(
        esp32_ble.BTLoggers.GATT,
        esp32_ble.BTLoggers.HID,
        esp32_ble.BTLoggers.L2CAP,
        esp32_ble.BTLoggers.BTM,
        esp32_ble.BTLoggers.SMP,
        esp32_ble.BTLoggers.SDP,
        esp32_ble.BTLoggers.APPL,
    )
    # Keep these narrow traces enabled while Classic HID support is stabilised.
    # ESP-IDF otherwise reduces every SDP failure to the same public ESP_FAIL.
    for category in ("HID", "SDP"):
        add_idf_sdkconfig_option(
            f"CONFIG_BT_LOG_{category}_TRACE_LEVEL_NONE", False
        )
        add_idf_sdkconfig_option(
            f"CONFIG_BT_LOG_{category}_TRACE_LEVEL_DEBUG", True
        )
        add_idf_sdkconfig_option(f"CONFIG_BT_LOG_{category}_TRACE_LEVEL", 5)
    for category in ("L2CAP", "BTM", "APPL"):
        add_idf_sdkconfig_option(
            f"CONFIG_BT_LOG_{category}_TRACE_LEVEL_DEBUG", False
        )
        add_idf_sdkconfig_option(
            f"CONFIG_BT_LOG_{category}_TRACE_LEVEL_NONE", True
        )
