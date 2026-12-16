import esphome.codegen as cg
from esphome.components import http_request, micro_wake_word, text_sensor
import esphome.config_validation as cv
from esphome.const import CONF_ID

DEPENDENCIES = ["esp32", "http_request", "micro_wake_word", "text_sensor"]
AUTO_LOAD = ["json", "sha256"]

CONF_MICRO_WAKE_WORD_ID = "micro_wake_word_id"
CONF_STATUS_ID = "status_id"

runtime_wake_words_ns = cg.esphome_ns.namespace("runtime_wake_words")
RuntimeWakeWords = runtime_wake_words_ns.class_("RuntimeWakeWords", cg.Component)

CONFIG_SCHEMA = cv.Schema(
    {
        cv.GenerateID(): cv.declare_id(RuntimeWakeWords),
        cv.Required(CONF_MICRO_WAKE_WORD_ID): cv.use_id(micro_wake_word.MicroWakeWord),
        cv.Required(http_request.CONF_HTTP_REQUEST_ID): cv.use_id(
            http_request.HttpRequestComponent
        ),
        cv.Required(CONF_STATUS_ID): cv.use_id(text_sensor.TextSensor),
    }
).extend(cv.COMPONENT_SCHEMA)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    cg.add(var.set_detector(await cg.get_variable(config[CONF_MICRO_WAKE_WORD_ID])))
    cg.add(var.set_http(await cg.get_variable(config[http_request.CONF_HTTP_REQUEST_ID])))
    cg.add(var.set_status(await cg.get_variable(config[CONF_STATUS_ID])))
