#include "tesla_ble_climate.h"
#include "tesla_ble_vehicle.h"

#include <esphome/core/log.h>

namespace esphome
{
  namespace tesla_ble_vehicle
  {
    TeslaBLEClimate::TeslaBLEClimate()
    {
      this->set_supported_custom_presets({PRESET_KEEP, PRESET_DOG, PRESET_CAMP, PRESET_DEFROST});
      this->current_temperature = NAN;
      this->target_temperature = NAN;
      this->mode = climate::CLIMATE_MODE_OFF;
      this->set_preset_(climate::CLIMATE_PRESET_NONE);
    }

    void TeslaBLEClimate::dump_config()
    {
      LOG_CLIMATE("", "Tesla BLE Climate", this);
      this->dump_traits_(TAG);
    }

    climate::ClimateTraits TeslaBLEClimate::traits()
    {
      auto traits = climate::ClimateTraits();
      traits.add_feature_flags(climate::CLIMATE_SUPPORTS_CURRENT_TEMPERATURE);
      traits.set_supported_modes({
          climate::CLIMATE_MODE_OFF,
          climate::CLIMATE_MODE_HEAT_COOL,
      });
      traits.set_supported_presets({
          climate::CLIMATE_PRESET_NONE,
      });
      traits.set_visual_min_temperature(TeslaBLEVehicle::MIN_CLIMATE_TEMP);
      traits.set_visual_max_temperature(TeslaBLEVehicle::MAX_CLIMATE_TEMP);
      traits.set_visual_target_temperature_step(0.5f);
      traits.set_visual_current_temperature_step(0.1f);
      return traits;
    }

    const char *TeslaBLEClimate::find_keeper_preset_(int state_tag) const
    {
      for (const auto &entry : CLIMATE_KEEPER_MAP)
      {
        if (entry.state_tag == state_tag)
        {
          return entry.preset_label;
        }
      }
      return nullptr;
    }

    const TeslaBLEClimate::ClimateKeeperMapping *TeslaBLEClimate::find_keeper_mapping_(StringRef preset) const
    {
      for (const auto &entry : CLIMATE_KEEPER_MAP)
      {
        if (preset == entry.preset_label)
        {
          return &entry;
        }
      }
      return nullptr;
    }

    bool TeslaBLEClimate::clear_defrost_()
    {
      if (!this->defrost_active_)
      {
        return false;
      }
      this->parent_->sendCarServerVehicleActionMessage(BLE_CarServer_VehicleAction::DEFROST_CAR, 0);
      this->defrost_active_ = false;
      return true;
    }

    void TeslaBLEClimate::clear_climate_keeper_()
    {
      if (this->climate_keeper_preset_ == nullptr)
      {
        return;
      }
      this->parent_->sendCarServerVehicleActionMessage(
          BLE_CarServer_VehicleAction::SET_CLIMATE_KEEPER,
          CarServer_HvacClimateKeeperAction_ClimateKeeperAction_E_ClimateKeeperAction_Off);
      this->climate_keeper_preset_ = nullptr;
    }

    void TeslaBLEClimate::apply_target_temperature_(const climate::ClimateCall &call)
    {
      if (!call.get_target_temperature().has_value())
      {
        return;
      }
      float target = *call.get_target_temperature();
      if (std::isnan(target) || (target < TeslaBLEVehicle::MIN_CLIMATE_TEMP) || (target > TeslaBLEVehicle::MAX_CLIMATE_TEMP))
      {
        ESP_LOGW(TAG, "Climate target temperature %.1f out of range %.0f-%.0f, ignoring",
                 target, TeslaBLEVehicle::MIN_CLIMATE_TEMP, TeslaBLEVehicle::MAX_CLIMATE_TEMP);
        return;
      }
      this->parent_->setClimateTemp(target);
      this->target_temperature = target;
    }

    void TeslaBLEClimate::turn_off_(const climate::ClimateCall &call)
    {
      this->clear_defrost_();
      this->clear_climate_keeper_();
      this->parent_->sendCarServerVehicleActionMessage(BLE_CarServer_VehicleAction::SET_HVAC_SWITCH, 0);
      this->mode = climate::CLIMATE_MODE_OFF;
      this->set_preset_(climate::CLIMATE_PRESET_NONE);
      this->apply_target_temperature_(call);
      this->publish_state();
    }

    void TeslaBLEClimate::apply_preset_(const climate::ClimateCall &call, bool turning_on)
    {
      const bool want_none = call.get_preset().has_value() && (*call.get_preset() == climate::CLIMATE_PRESET_NONE);
      const bool want_custom = call.has_custom_preset();
      const StringRef custom_preset = call.get_custom_preset();

      if (want_custom && (custom_preset == PRESET_DEFROST))
      {
        this->apply_target_temperature_(call);
        this->clear_climate_keeper_();
        this->parent_->sendCarServerVehicleActionMessage(BLE_CarServer_VehicleAction::DEFROST_CAR, 1);
        this->defrost_active_ = true;
        this->mode = climate::CLIMATE_MODE_HEAT_COOL;
        this->set_custom_preset_(PRESET_DEFROST);
        return;
      }

      const ClimateKeeperMapping *requested_keeper = want_custom ? this->find_keeper_mapping_(custom_preset) : nullptr;
      if (requested_keeper != nullptr)
      {
        // Clear defrost before ensuring HVAC is on, as turning off max defrost can stop HVAC
        const bool cleared_defrost = this->clear_defrost_();
        if (turning_on || cleared_defrost || (this->mode == climate::CLIMATE_MODE_OFF))
        {
          // Climate keeper requires HVAC to be running
          this->parent_->sendCarServerVehicleActionMessage(BLE_CarServer_VehicleAction::SET_HVAC_SWITCH, 1);
          this->mode = climate::CLIMATE_MODE_HEAT_COOL;
        }
        this->apply_target_temperature_(call);
        this->parent_->sendCarServerVehicleActionMessage(
            BLE_CarServer_VehicleAction::SET_CLIMATE_KEEPER, requested_keeper->action);
        this->climate_keeper_preset_ = requested_keeper->preset_label;
        this->mode = climate::CLIMATE_MODE_HEAT_COOL;
        this->set_custom_preset_(requested_keeper->preset_label);
        return;
      }

      if (want_none)
      {
        this->clear_defrost_();
        this->clear_climate_keeper_();
        this->set_preset_(climate::CLIMATE_PRESET_NONE);
      }

      if (turning_on)
      {
        this->parent_->sendCarServerVehicleActionMessage(BLE_CarServer_VehicleAction::SET_HVAC_SWITCH, 1);
        this->mode = climate::CLIMATE_MODE_HEAT_COOL;
      }

      this->apply_target_temperature_(call);
    }

    void TeslaBLEClimate::update_from_climate_state(const CarServer_ClimateState &climate_state)
    {
      if (climate_state.which_optional_inside_temp_celsius)
      {
        this->current_temperature = climate_state.optional_inside_temp_celsius.inside_temp_celsius;
      }
      if (climate_state.which_optional_driver_temp_setting)
      {
        this->target_temperature = climate_state.optional_driver_temp_setting.driver_temp_setting;
      }
      if (climate_state.which_optional_is_climate_on)
      {
        this->mode = climate_state.optional_is_climate_on.is_climate_on
                         ? climate::CLIMATE_MODE_HEAT_COOL
                         : climate::CLIMATE_MODE_OFF;
      }

      if (climate_state.has_defrost_mode)
      {
        this->defrost_active_ = (climate_state.defrost_mode.which_type != CarServer_ClimateState_DefrostMode_Off_tag);
      }

      if (climate_state.has_climate_keeper_mode)
      {
        this->climate_keeper_preset_ = this->find_keeper_preset_(climate_state.climate_keeper_mode.which_type);
      }

      if (this->defrost_active_)
      {
        this->set_custom_preset_(PRESET_DEFROST);
      }
      else if (this->climate_keeper_preset_ != nullptr)
      {
        this->set_custom_preset_(this->climate_keeper_preset_);
      }
      else if (climate_state.has_climate_keeper_mode || climate_state.has_defrost_mode)
      {
        this->set_preset_(climate::CLIMATE_PRESET_NONE);
      }

      this->publish_state();
    }

    void TeslaBLEClimate::set_unknown()
    {
      this->current_temperature = NAN;
      this->target_temperature = NAN;
      this->mode = climate::CLIMATE_MODE_OFF;
      this->defrost_active_ = false;
      this->climate_keeper_preset_ = nullptr;
      this->set_preset_(climate::CLIMATE_PRESET_NONE);
      this->publish_state();
    }

    void TeslaBLEClimate::control(const climate::ClimateCall &call)
    {
      if (this->parent_ == nullptr)
      {
        ESP_LOGW(TAG, "No parent TeslaBLEVehicle configured, ignoring climate call");
        return;
      }

      const bool turning_off = call.get_mode().has_value() && (*call.get_mode() == climate::CLIMATE_MODE_OFF);
      if (turning_off)
      {
        this->turn_off_(call);
        return;
      }

      const bool turning_on = call.get_mode().has_value() && (*call.get_mode() == climate::CLIMATE_MODE_HEAT_COOL);
      this->apply_preset_(call, turning_on);
      this->publish_state();
    }

  }  // namespace tesla_ble_vehicle
}  // namespace esphome
