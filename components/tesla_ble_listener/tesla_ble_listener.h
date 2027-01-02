#pragma once

#include "esphome/core/component.h"
#include "esphome/core/defines.h"
#include "esphome/core/helpers.h"
#include "esphome/core/preferences.h"
#include "esphome/components/esp32_ble_tracker/esp32_ble_tracker.h"
#ifdef USE_TESLA_BLE_LISTENER_CLIENT
#include "esphome/components/ble_client/ble_client.h"
#endif

#include <string>
#include <utility>

namespace esphome
{
  namespace tesla_ble_listener
  {

    std::string get_vin_advertisement_name(const char *vin);

    /*
    *   Looks for the car's BLE advertisements, whose name is derived from the VIN. Without a BLE client it only logs them.
    *   If the BLE client has no MAC address in its configuration (it is 00:00:00:00:00:00), it is given the one found, which is
    *   also saved for the next boot.
    */
    class TeslaBLEListener : public Component, public esp32_ble_tracker::ESPBTDeviceListener
    {
    public:
      void setup() override;
      void dump_config() override;
      bool parse_device(const esp32_ble_tracker::ESPBTDevice &device) override;
      void set_vin(const char *vin) { vin_ad_name_ = get_vin_advertisement_name(vin); }
      template<typename F> void add_on_seen_callback(F &&callback) { seen_callback_.add(std::forward<F>(callback)); }
#ifdef USE_TESLA_BLE_LISTENER_CLIENT
      void set_client(ble_client::BLEClient *client) { client_ = client; }
      bool is_connected() { return client_ != nullptr && client_->connected(); }
#else
      bool is_connected() { return false; }
#endif

    protected:
      std::string vin_ad_name_;
      uint64_t address_{0}; // 0 = not known yet
      CallbackManager<void()> seen_callback_{};
#ifdef USE_TESLA_BLE_LISTENER_CLIENT
      bool parse_client_device_(const esp32_ble_tracker::ESPBTDevice &device);
      void found_address_(uint64_t address);

      ble_client::BLEClient *client_{nullptr};
      ESPPreferenceObject address_pref_;
      bool use_found_address_{false}; // The client has no address in its configuration
      bool address_was_saved_{false}; // A saved address was loaded at boot
      bool reboot_scheduled_{false};  // Reboot once after the first discovery
#endif
    };

  } // namespace tesla_ble_listener
} // namespace esphome
