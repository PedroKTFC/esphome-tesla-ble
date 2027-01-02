import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import binary_sensor
from esphome.const import CONF_TIMEOUT

from . import CONF_TESLA_BLE_LISTENER_ID, TeslaBLEListener, tesla_ble_listener_ns

DEPENDENCIES = ["tesla_ble_listener"]

TeslaBLESeenBinarySensor = tesla_ble_listener_ns.class_(
    "TeslaBLESeenBinarySensor", binary_sensor.BinarySensor, cg.Component
)

# On while the car is connected or has been seen (BLE advertisements) in the last `timeout`
CONFIG_SCHEMA = (
    binary_sensor.binary_sensor_schema(TeslaBLESeenBinarySensor)
    .extend(
        {
            cv.GenerateID(CONF_TESLA_BLE_LISTENER_ID): cv.use_id(TeslaBLEListener),
            cv.Optional(CONF_TIMEOUT, default="5min"): cv.positive_time_period_milliseconds,
        }
    )
    .extend(cv.COMPONENT_SCHEMA)
)


async def to_code(config):
    var = await binary_sensor.new_binary_sensor(config)
    await cg.register_component(var, config)
    listener = await cg.get_variable(config[CONF_TESLA_BLE_LISTENER_ID])
    cg.add(var.set_listener(listener))
    cg.add(var.set_timeout(config[CONF_TIMEOUT]))
