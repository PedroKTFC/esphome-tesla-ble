#include "tesla_ble_listener.h"
#include "esphome/core/application.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"
#include <psa/crypto.h>
#include <string>
#include <cinttypes>

namespace esphome
{
  namespace tesla_ble_listener
  {
    static const char *const TAG = "tesla_ble_listener";

    std::string get_vin_advertisement_name(const char *vin)
    {
      // * BLE advertisement local name: `S + <ID> + C`, where `<ID>` is the
      //  lower-case hex-encoding of the first eight bytes of the SHA1 digest of the
      //  Vehicle Identification Number (VIN). For example, If the VIN is
      //  `5YJS0000000000000`, then the BLE advertisement Local Name is
      //  `S1a87a5a75f3df858C`.

      unsigned char vin_sha1[20];
      size_t vin_length = 17; // Assuming standard VIN length
      // The PSA API is available with both Mbed TLS 3 and 4 (ESP-IDF 5 and 6),
      // unlike mbedtls/sha1.h. psa_crypto_init() is safe to call more than once.
      size_t hash_length = 0;
      psa_status_t status = psa_crypto_init();
      if (status == PSA_SUCCESS)
      {
        status = psa_hash_compute(PSA_ALG_SHA_1, (const uint8_t *)vin, vin_length,
                                  vin_sha1, sizeof(vin_sha1), &hash_length);
      }
      if (status != PSA_SUCCESS)
      {
        ESP_LOGE(TAG, "Failed to calculate SHA1 of VIN (PSA status %" PRId32 ")", (int32_t) status);
        return "";
      }

      char result[19]; // 'S' + 16 hex chars + 'C' + null terminator
      result[0] = 'S';
      for (int i = 0; i < 8; i++)
      {
        snprintf(&result[1 + i * 2], 3, "%02x", vin_sha1[i]);
      }
      result[17] = 'C';
      result[18] = '\0'; // Null terminator for safe printing

      std::string result_str(result);
      ESP_LOGD(TAG, "VIN advertisement name: %s", result_str.c_str());
      return result_str;
    }

    static const char *address_to_str(uint64_t address, char *buffer)
    {
      uint8_t mac[6];
      for (int i = 0; i < 6; i++)
        mac[i] = (address >> (40 - i * 8)) & 0xFF;
      format_mac_addr_upper(mac, buffer);
      return buffer;
    }

    void TeslaBLEListener::setup()
    {
#ifdef USE_TESLA_BLE_LISTENER_CLIENT
      if (this->client_ == nullptr)
        return;
      this->address_ = this->client_->get_address();
      this->use_found_address_ = (this->address_ == 0);
      if (!this->use_found_address_)
        return;
      // The key depends on the VIN, so the address of another car is never used
      this->address_pref_ = global_preferences->make_preference<uint64_t>(fnv1_hash("tesla_ble_listener_" + this->vin_ad_name_));
      uint64_t saved_address = 0;
      if (this->address_pref_.load(&saved_address) && saved_address != 0)
      {
        this->address_ = saved_address;
        this->address_was_saved_ = true;
        this->client_->set_address(saved_address);
      }
#endif
    }

    void TeslaBLEListener::dump_config()
    {
      char mac[MAC_ADDRESS_PRETTY_BUFFER_SIZE];
      ESP_LOGCONFIG(TAG, "Tesla BLE Listener:");
      ESP_LOGCONFIG(TAG, "  Car BLE name: %s", this->vin_ad_name_.c_str());
      ESP_LOGCONFIG(TAG, "  Car MAC address: %s", this->address_ == 0 ? "not found yet, looking for the car" : address_to_str(this->address_, mac));
    }

#ifdef USE_TESLA_BLE_LISTENER_CLIENT
    void TeslaBLEListener::found_address_(uint64_t address)
    {
      char mac[MAC_ADDRESS_PRETTY_BUFFER_SIZE];
      if (!this->use_found_address_)
      {
        ESP_LOGW(TAG, "The car with this VIN has MAC address %s, but ble_mac_address is different. Correct it, or remove it to use the one found", address_to_str(address, mac));
        this->address_ = address; // Only warn once
        return;
      }
      auto state = this->client_->state();
      if (state != esp32_ble_tracker::ClientState::IDLE && state != esp32_ble_tracker::ClientState::INIT)
        return; // Not while it is being used, try again with the next advertisement
      bool first_discovery = !this->address_was_saved_ && this->address_ == 0;
      this->client_->set_address(address);
      bool saved = this->address_pref_.save(&address);
      if (!saved)
        ESP_LOGW(TAG, "Failed to save the MAC address, the car will be looked for again after a reboot");
      this->address_ = address;
      ESP_LOGI(TAG, "Found Tesla vehicle | Name: %s | MAC: %s", this->vin_ad_name_.c_str(), address_to_str(address, mac));
      // Giving the client its address while it is already running can leave it
      // half working (sensors update, controls do not) until a reboot, so do
      // that reboot ourselves once, right after the first discovery. Only when
      // the address was saved, otherwise every boot would reboot again.
      if (first_discovery && saved && !this->reboot_scheduled_)
      {
        this->reboot_scheduled_ = true;
        ESP_LOGW(TAG, "First time this car was found, rebooting in 30s so the BLE client starts with its address");
        this->set_timeout("tesla_ble_listener_first_discovery_reboot", 30000, []() { App.safe_reboot(); });
      }
    }
#endif

    bool TeslaBLEListener::parse_device(const esp32_ble_tracker::ESPBTDevice &device)
    {
#ifdef USE_TESLA_BLE_LISTENER_CLIENT
      if (this->client_ != nullptr)
        return this->parse_client_device_(device);
#endif
      // Without a client (package listener.yml) this only shows the devices in the logs
      ESP_LOGD(TAG, "Parsing device: [%s]: %s", device.address_str().c_str(), device.get_name().c_str());
      if (device.get_name() != this->vin_ad_name_)
        return false;
      ESP_LOGI(TAG, "Found Tesla vehicle | Name: %s | MAC: %s", device.get_name().c_str(), device.address_str().c_str());
      this->address_ = device.address_uint64();
      this->seen_callback_.call();
      return true;
    }

#ifdef USE_TESLA_BLE_LISTENER_CLIENT
    bool TeslaBLEListener::parse_client_device_(const esp32_ble_tracker::ESPBTDevice &device)
    {
      uint64_t address = device.address_uint64();
      bool name_matches = !this->vin_ad_name_.empty() && device.get_name() == this->vin_ad_name_;
      // Not every advertisement includes the name
      if (!name_matches && (this->address_ == 0 || address != this->address_))
        return false;

      // ESPHome clears the client's address if it is disabled just before connecting, so give it again
      bool client_lost_address = this->use_found_address_ && this->client_->get_address() == 0;
      if (address != this->address_ || client_lost_address)
        this->found_address_(address);
      this->seen_callback_.call();
      return true;
    }
#endif
  } // namespace tesla_ble_listener
} // namespace esphome
