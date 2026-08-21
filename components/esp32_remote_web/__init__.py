import esphome.codegen as cg
import esphome.config_validation as cv
from esphome import pins
from esphome.components import esp32_remote, socket
from esphome.const import CONF_ID

CODEOWNERS = []
DEPENDENCIES = ["esp32_remote", "wifi"]
AUTO_LOAD = ["socket"]

CONF_REMOTE_ID = "remote_id"
CONF_HTTP_PORT = "http_port"
CONF_CONFIRMATION_BUTTON_PIN = "confirmation_button_pin"

web_ns = cg.esphome_ns.namespace("esp32_remote_web")
ESP32RemoteWeb = web_ns.class_("ESP32RemoteWeb", cg.Component)

CONFIG_SCHEMA = cv.All(
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(ESP32RemoteWeb),
            cv.Required(CONF_REMOTE_ID): cv.use_id(esp32_remote.ESP32Remote),
            cv.Optional(CONF_HTTP_PORT, default=80): cv.port,
            cv.Required(CONF_CONFIRMATION_BUTTON_PIN): pins.gpio_input_pin_schema,
        }
    ).extend(cv.COMPONENT_SCHEMA),
    socket.consume_sockets(2, "esp32_remote_web_http"),
    socket.consume_sockets(1, "esp32_remote_web_http", socket.SocketType.TCP_LISTEN),
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    remote = await cg.get_variable(config[CONF_REMOTE_ID])
    cg.add(var.set_remote(remote))
    cg.add(var.set_http_port(config[CONF_HTTP_PORT]))
    pin = await cg.gpio_pin_expression(config[CONF_CONFIRMATION_BUTTON_PIN])
    cg.add(var.set_confirmation_button_pin(pin))
