import re

import esphome.codegen as cg
import esphome.config_validation as cv
from esphome.components import ble_client, esp32_ble_tracker
from esphome.const import CONF_ID

CODEOWNERS = ["@yoziru"]
DEPENDENCIES = ["esp32_ble_tracker"]
CONF_VIN = "vin"
CONF_TESLA_BLE_LISTENER_ID = "tesla_ble_listener_id"

tesla_ble_listener_ns = cg.esphome_ns.namespace("tesla_ble_listener")
TeslaBLEListener = tesla_ble_listener_ns.class_(
    "TeslaBLEListener", cg.Component, esp32_ble_tracker.ESPBTDeviceListener
)


def validate_vin(value):
    # A mistyped VIN compiles fine but then the car is never found, so catch
    # it here. VINs are 17 characters and never contain I, O or Q.
    value = cv.string(value).strip().upper()
    if not re.fullmatch(r"[A-HJ-NPR-Z0-9]{17}", value):
        raise cv.Invalid(
            f"'{value}' is not a valid VIN: it must be 17 characters "
            "(letters and digits, without I, O or Q)"
        )
    return value


CONFIG_SCHEMA = (
    cv.Schema(
        {
            cv.GenerateID(): cv.declare_id(TeslaBLEListener),
            cv.Required(CONF_VIN): validate_vin,
            # The BLE client to give the car's MAC address to, if it does not have one in its configuration
            cv.Optional(ble_client.CONF_BLE_CLIENT_ID): cv.use_id(ble_client.BLEClient),
        }
    )
    .extend(esp32_ble_tracker.ESP_BLE_DEVICE_SCHEMA)
    .extend(cv.COMPONENT_SCHEMA)
)


async def to_code(config):
    var = cg.new_Pvariable(config[CONF_ID])
    await cg.register_component(var, config)
    await esp32_ble_tracker.register_ble_device(var, config)

    cg.add(var.set_vin(config[CONF_VIN]))
    if ble_client.CONF_BLE_CLIENT_ID in config:
        cg.add_define("USE_TESLA_BLE_LISTENER_CLIENT")
        client = await cg.get_variable(config[ble_client.CONF_BLE_CLIENT_ID])
        cg.add(var.set_client(client))
