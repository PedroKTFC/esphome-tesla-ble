#include <esp_random.h>
#include <esphome/core/helpers.h>
#include <esphome/core/alloc_helpers.h>
#include <esphome/core/log.h>
#include <nvs_flash.h>
#include <pb_decode.h>
#include <algorithm>
#include <cstring>
#include <ctime>
#include <type_traits>

#include <car_server.pb.h>
#include <client.h>
#include <errors.h>
#include <peer.h>
#include <keys.pb.h>
#include <tb_utils.h>
#include <universal_message.pb.h>
#include <vcsec.pb.h>

#include "log.h"
#include "tesla_ble_vehicle.h"
#include "tesla_ble_climate.h"

namespace esphome::tesla_ble_vehicle
{
  void TeslaBLEVehicle::dump_config()
    {
      ESP_LOGCONFIG(TAG, "Tesla BLE Vehicle:");
      ESP_LOGCONFIG(TAG, "  Key role: %s", this->key_role_ == Keys_Role_ROLE_CHARGING_MANAGER ? "charging_manager" : "driver");
      LOG_BINARY_SENSOR("  ", "Asleep Sensor", binary_sensors_[static_cast<size_t>(BinarySensorId::IsAsleep)]);
    }
    TeslaBLEVehicle::TeslaBLEVehicle() : tesla_ble_client_(new TeslaBLE::Client{})
    {
      ESP_LOGCONFIG(TAG, "Constructing Tesla BLE Vehicle component");
    }
  void TeslaBLEVehicle::setup()
    {
      ESP_LOGCONFIG(TAG, "Setting up TeslaBLEVehicle");
      this->service_uuid_ = espbt::ESPBTUUID::from_raw(SERVICE_UUID);
      this->read_uuid_ = espbt::ESPBTUUID::from_raw(READ_UUID);
      this->write_uuid_ = espbt::ESPBTUUID::from_raw(WRITE_UUID);
      ble_disconnected_time_ = millis(); // Initialise disconnect time on startup
      ble_read_buffer_.reserve(MAX_BLE_MESSAGE_SIZE);
      schedules_json_.reserve(2048);
      if (!this->initializeFlash() || !this->openNVSHandle())
      {
        ESP_LOGE (TAG, "NVS unavailable, component disabled (stored data untouched)");
        this->mark_failed();
        return;
      }
      if (psa_crypto_init() != PSA_SUCCESS)
      {
        ESP_LOGE(TAG, "PSA crypto init failed");
        this->mark_failed();
        return;
      }
      key_ready_ = (this->initializePrivateKey() == 0);
      if (key_ready_)
        this->loadSessionInfo();
      else
      {
        ESP_LOGE(TAG, "Private key unavailable - see log above, use regenerate_key");
        this->status_set_error();
      }
    }
  bool TeslaBLEVehicle::initializeFlash()
    {
      esp_err_t err = nvs_flash_init();
      if (err != ESP_OK)
        ESP_LOGE(TAG, "Failed to initialize flash: %s", esp_err_to_name(err));
      return (err == ESP_OK);
    }
  bool TeslaBLEVehicle::openNVSHandle()
    {
      esp_err_t err = nvs_open("storage", NVS_READWRITE, &this->storage_handle_);
      if (err != ESP_OK)
        ESP_LOGE(TAG, "Failed to open NVS handle: %s", esp_err_to_name(err));
      return (err == ESP_OK);
    }
  int TeslaBLEVehicle::initializePrivateKey()
    {
      int rc = nvs_initialize_private_key();
      if (rc != 0)
        ESP_LOGE(TAG, "Failed to initialize private key (%d), stored key left untouched", rc);
      return rc;
    }
  void TeslaBLEVehicle::loadSessionInfo()
    {
      loadDomainSessionInfo(UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY);
      loadDomainSessionInfo(UniversalMessage_Domain_DOMAIN_INFOTAINMENT);
    }
  void TeslaBLEVehicle::loadDomainSessionInfo(UniversalMessage_Domain domain)
    {
      ESP_LOGCONFIG(TAG, "Loading %s session info from NVS..", domain_to_string(domain));
      Signatures_SessionInfo session_info = Signatures_SessionInfo_init_default;
      if (nvs_load_session_info(&session_info, domain) != 0)
      {
        ESP_LOGW(TAG, "Failed to load %s session info from NVS", domain_to_string(domain));
      }
    }
  void TeslaBLEVehicle::process_command_queue()
    {
      if (command_queue_.empty())
      {
        return;
      }
      BLECommand current_command = command_queue_.front();
      uint32_t now = millis();
      // Overall timeout check
      if ((now - current_command.started_at) > COMMAND_TIMEOUT)
      {
        ESP_LOGW(TAG, "[%s] Command timed out after %d ms with %d commands in the queue", current_command.execute_name.c_str(), COMMAND_TIMEOUT, command_queue_.size());
        pop_command_and_tidy_up ();
        return;
      }
      switch (current_command.state)
      {
      case BLECommandState::IDLE:
        ESP_LOGI(TAG, "[%s] Preparing command.. action value %d", current_command.execute_name.c_str(), to_underlying (current_command.action));
        /*
         * If the car is asleep and the command is an Infotainment data request (identified by a "get" in the execute_name
         * field), then ignore the request as we don't want to risk waking the car.
         */
        if (binary_sensors_[static_cast<size_t>(BinarySensorId::IsAsleep)]->state && (current_command.execute_name.find("get") == 0))
        {
          ESP_LOGI(TAG, "[%s] Car is asleep, don't wake for a 'get' command", current_command.execute_name.c_str());
          pop_command_and_tidy_up ();
          return;
        }
        current_command.started_at = now;
        switch (current_command.domain)
        {
        case UniversalMessage_Domain_DOMAIN_BROADCAST:
          ESP_LOGD(TAG, "[%s] No auth required, executing command..", current_command.execute_name.c_str());
          current_command.state = BLECommandState::READY;
          break;
        case UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY:
          ESP_LOGD(TAG, "[%s] VCSEC required, validating VCSEC session..", current_command.execute_name.c_str());
          current_command.state = BLECommandState::WAITING_FOR_VCSEC_AUTH;
          break;
        case UniversalMessage_Domain_DOMAIN_INFOTAINMENT:
          ESP_LOGD(TAG, "[%s] INFOTAINMENT required, validating INFOTAINMENT session..", current_command.execute_name.c_str());
          current_command.state = BLECommandState::WAITING_FOR_INFOTAINMENT_AUTH;
          break;
        }
        break;
      case BLECommandState::WAITING_FOR_VCSEC_AUTH:
        if (now - current_command.last_tx_at > MAX_LATENCY)
        {
          auto session = tesla_ble_client_->getPeer(UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY);
          if (session->isInitialized())
          {
            ESP_LOGD(TAG, "[%s] VCSEC session authenticated", current_command.execute_name.c_str());
            switch (current_command.domain)
            {
            case UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY:
              current_command.state = BLECommandState::READY;
              break;
            case UniversalMessage_Domain_DOMAIN_INFOTAINMENT:
              ESP_LOGD(TAG, "[%s] Validating INFOTAINMENT session..", current_command.execute_name.c_str());
              current_command.state = BLECommandState::WAITING_FOR_INFOTAINMENT_AUTH;
              break;
            case UniversalMessage_Domain_DOMAIN_BROADCAST:
              ESP_LOGE(TAG, "[%s] Invalid state: VCSEC authenticated but no auth required", current_command.execute_name.c_str());
              pop_command_and_tidy_up ();
              return;
            }
            break;
          }
          else
          {
            ESP_LOGW(TAG, "[%s] VCSEC auth expired, refreshing session..", current_command.execute_name.c_str());
            current_command.retry_count++;
            ESP_LOGD(TAG, "[%s] Waiting for VCSEC auth | attempt %d/%d", current_command.execute_name.c_str(), current_command.retry_count, MAX_RETRIES);
            if (current_command.retry_count <= MAX_RETRIES)
            {
              //sendSessionInfoRequest(UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY);
              sendSessionInfoRequest(UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY);
              current_command.last_tx_at = now;
              current_command.state = BLECommandState::WAITING_FOR_VCSEC_AUTH_RESPONSE;
            }
            else
            {
              ESP_LOGE(TAG, "[%s] Failed to authenticate VCSEC after %d retries, giving up", current_command.execute_name.c_str(), MAX_RETRIES);
              pop_command_and_tidy_up ();
              return;
            }
          }
        }
        break;
      case BLECommandState::WAITING_FOR_VCSEC_AUTH_RESPONSE:
        if (now - current_command.last_tx_at > MAX_LATENCY)
        {
          ESP_LOGW(TAG, "[%s] Timeout while waiting for VCSEC SessionInfo, retrying..", current_command.execute_name.c_str());
          current_command.state = BLECommandState::WAITING_FOR_VCSEC_AUTH;
        }
        break;
      case BLECommandState::WAITING_FOR_INFOTAINMENT_AUTH:
        if (now - current_command.last_tx_at > MAX_LATENCY)
        {
          if (!binary_sensors_[static_cast<size_t>(BinarySensorId::IsAsleep)]->state == false)
          {
            ESP_LOGW(TAG, "[%s] Car is asleep, initiating wake..", current_command.execute_name.c_str());
            current_command.state = BLECommandState::WAITING_FOR_WAKE;
          }
          else
          {
            auto session = tesla_ble_client_->getPeer(UniversalMessage_Domain_DOMAIN_INFOTAINMENT);
            if (session->isInitialized())
            {
              ESP_LOGD(TAG, "[%s] INFOTAINMENT authenticated", current_command.execute_name.c_str());
              current_command.state = BLECommandState::READY;
            }
            else
            {
              ESP_LOGW(TAG, "[%s] INFOTAINMENT auth expired, refreshing session..", current_command.execute_name.c_str());
              current_command.retry_count++;
              ESP_LOGD(TAG, "[%s] Waiting for INFOTAINMENT auth.. | attempt %d/%d", current_command.execute_name.c_str(), current_command.retry_count, MAX_RETRIES);
              if (current_command.retry_count <= MAX_RETRIES)
              {
                sendSessionInfoRequest(UniversalMessage_Domain_DOMAIN_INFOTAINMENT);
                //sendSessionInfoRequest(UniversalMessage_Domain_DOMAIN_INFOTAINMENT); // Original had line duplicated. Removed but left commented in case there was a reason for it
                current_command.last_tx_at = now;
                current_command.state = BLECommandState::WAITING_FOR_INFOTAINMENT_AUTH_RESPONSE;
              }
              else
              {
                ESP_LOGE(TAG, "[%s] Failed INFOTAINMENT auth after %d retries, giving up", current_command.execute_name.c_str(), MAX_RETRIES);
                pop_command_and_tidy_up ();
                return;
              }
            }
          }
        }
        break;
      case BLECommandState::WAITING_FOR_WAKE:
        if ((now - current_command.last_tx_at) > MAX_LATENCY)
        {
          if (current_command.retry_count > MAX_RETRIES)
          {
            ESP_LOGE(TAG, "[%s] Failed to wake vehicle after %d retries", current_command.execute_name.c_str(), MAX_RETRIES);
            pop_command_and_tidy_up ();
            return;
          }
          else
          {
            ESP_LOGD(TAG, "[%s] Sending wake command | attempt %d/%d", current_command.execute_name.c_str(), current_command.retry_count, MAX_RETRIES);
            int result = this->sendVCSECActionMessage(VCSEC_RKEAction_E_RKE_ACTION_WAKE_VEHICLE);
            if (result != 0)
            {
              ESP_LOGE(TAG, "[%s] Failed to send wake command", current_command.execute_name.c_str());
            }
            current_command.last_tx_at = now;
            current_command.retry_count++;
            current_command.state = BLECommandState::WAITING_FOR_WAKE_RESPONSE;
          }
        }
        break;
      case BLECommandState::WAITING_FOR_WAKE_RESPONSE:
        if ((now - current_command.last_tx_at) > MAX_LATENCY)
        {
          if (binary_sensors_[static_cast<size_t>(BinarySensorId::IsAsleep)]->state == false)
          {
            if (strcmp(current_command.execute_name.c_str(), "wake vehicle") == 0) {
              ESP_LOGD(TAG, "[%s] Vehicle is awake, command completed", current_command.execute_name.c_str());
            pop_command_and_tidy_up ();
            return;
            }
            else {
              ESP_LOGD(TAG, "[%s] Vehicle is awake, waiting for infotainment auth", current_command.execute_name.c_str());
              current_command.state = BLECommandState::WAITING_FOR_INFOTAINMENT_AUTH;
              current_command.retry_count = 0;
            }
          }
          else
          {
            // send info status
            ESP_LOGD(TAG, "[%s] Polling for wake response.. | attempt %d/%d", current_command.execute_name.c_str(), current_command.retry_count, MAX_RETRIES);
            // alternate between sending wake command and info status
            // vehicle can need multiple wake commands to wake up
            if ((current_command.retry_count % 2) == 0)
            {
              int result = this->sendVCSECActionMessage(VCSEC_RKEAction_E_RKE_ACTION_WAKE_VEHICLE);
              if (result != 0)
              {
                ESP_LOGE(TAG, "[%s] Failed to send wake command", current_command.execute_name.c_str());
              }
            }
            else
            {
              int result = this->sendVCSECInformationRequest();
              if (result != 0)
              {
                ESP_LOGE(TAG, "[%s] Failed to send VCSECInformationRequest", current_command.execute_name.c_str());
              }
            }
            current_command.last_tx_at = now;
            current_command.retry_count++;

            if (current_command.retry_count > MAX_RETRIES)
            {
              ESP_LOGE(TAG, "[%s] Failed to wake up vehicle after %d retries", current_command.execute_name.c_str(), MAX_RETRIES);
              pop_command_and_tidy_up ();
              return;
            }
          }
        }
        break;
      case BLECommandState::WAITING_FOR_LOCK_RESPONSE:
        /*
        *   If the car lock state is as requested, the command has completed successfully. Otherwise if the car's been given enough time
        *   to respond to the last info request (which is sent after a short delay from sending the (un)lock command), try sending
        *   the (un)lock command again.
        */
        if (((binary_sensors_[static_cast<size_t>(BinarySensorId::IsUnlocked)]->state == true) and (strcmp(current_command.execute_name.c_str(), "unlock vehicle") == 0)) or
            ((binary_sensors_[static_cast<size_t>(BinarySensorId::IsUnlocked)]->state == false) and (strcmp(current_command.execute_name.c_str(), "lock vehicle") == 0)))
        {
          ESP_LOGI (TAG, "[%s] Vehicle is (un)locked as required so command completed", current_command.execute_name.c_str());
          pop_command_and_tidy_up ();
          return;
        }
        else if ((current_command.done_times == 0) and ((now - current_command.last_tx_at) > RX_TIMEOUT)) 
        { // Allow some time for the (un)lock command to do its thing before checking if it's worked
          int result = this->sendVCSECInformationRequest();
          if (result != 0)
          {
            ESP_LOGE(TAG, "[%s] Failed to send VCSECInformationRequest", current_command.execute_name.c_str());
          }
          current_command.done_times = 1; // Avoid repeatedly sending info requests
        }
        else if ((now - current_command.last_tx_at) > MAX_LATENCY)
        {
          ESP_LOGW (TAG, "[%s] Timed out while waiting for successful (un)lock", current_command.execute_name.c_str());
          current_command.state = BLECommandState::READY;
        }
        break;
      case BLECommandState::WAITING_FOR_INFOTAINMENT_AUTH_RESPONSE:
        if (now - current_command.last_tx_at > MAX_LATENCY)
        {
          ESP_LOGW(TAG, "[%s] Timeout while waiting for INFOTAINMENT SessionInfo, retrying..", current_command.execute_name.c_str());
          current_command.state = BLECommandState::WAITING_FOR_INFOTAINMENT_AUTH;
          current_command.retry_count++;
        }
        break;
      case BLECommandState::READY:
        // Ready to send a command
        if (now - current_command.last_tx_at > MAX_LATENCY)
        {
          current_command.retry_count++;
          if (current_command.retry_count > MAX_RETRIES)
          {
            ESP_LOGE(TAG, "[%s] Failed to execute command after %d retries, giving up", current_command.execute_name.c_str(), MAX_RETRIES);
            pop_command_and_tidy_up ();
            return;
          }
          else
          {
            ESP_LOGI(TAG, "[%s] Executing command.. | attempt %d/%d", current_command.execute_name.c_str(), current_command.retry_count, MAX_RETRIES);
            int result = current_command.execute();
            if (result == 0)
            {
              ESP_LOGI(TAG, "[%s] Command executed, waiting for response..", current_command.execute_name.c_str());
              current_command.last_tx_at = now;

              if (strcmp(current_command.execute_name.c_str(), "wake vehicle") == 0)
              {
                current_command.state = BLECommandState::WAITING_FOR_WAKE_RESPONSE;
              }
              else if ((strcmp(current_command.execute_name.c_str(), "unlock vehicle") == 0) or
                       (strcmp(current_command.execute_name.c_str(), "lock vehicle") == 0))
              {
                current_command.state = BLECommandState::WAITING_FOR_LOCK_RESPONSE;
                current_command.done_times = 0;
              }
              else
              {
                current_command.state = BLECommandState::WAITING_FOR_RESPONSE;
              }
            }
            else
            {
              ESP_LOGE(TAG, "[%s] Command execution failed, retrying..", current_command.execute_name.c_str());
            }
          }
        }
        break;
      case BLECommandState::WAITING_FOR_RESPONSE:
        if ((now - current_command.last_tx_at) > MAX_LATENCY)
        {
          if (current_command.execute_name.rfind("move closure", 0) == 0)
          {
            /*
            *   Resending a closure move while the closure is already moving makes the vehicle stop and restart it
            *   (the boot visibly pauses). The VCSEC session was validated before sending, so assume it was accepted.
            *   A VCSEC ERROR/WAIT status still triggers a retry.
            */
            ESP_LOGW(TAG, "[%s] No response received, not resending closure move", current_command.execute_name.c_str());
            pop_command_and_tidy_up ();
            return;
          }
          ESP_LOGW(TAG, "[%s] Timed out while waiting for command response", current_command.execute_name.c_str());
          current_command.state = BLECommandState::READY; // Maybe retry if too many attempts haven't been tried
          this->ble_read_buffer_.clear();         // Clear anything that's been received
          if (!response_queue_.empty())           // Empty the response queue if there's anything in it
          {
            response_queue_.pop();
          }
        }
        break;
      case BLECommandState::WAITING_FOR_GET_POST_SET:
        /*
        *   Command was issued so want to see its outcome. Allow a delay for the command to complete before requesting the data
        */
        if ((now - current_command.last_tx_at) > RX_TIMEOUT)
        {
          auto& detail = get_action_detail(current_command.action);
          ESP_LOGI (TAG, "[%s] Action message waiting before sending get %d", current_command.execute_name.c_str(), static_cast<int>(detail.getOnSet));
          switch (detail.getOnSet)
          {
            case GetOnSet::GetChargeState:
              sendCarServerVehicleActionMessage (BLE_CarServer_VehicleAction::GET_CHARGE_STATE, 0);
              break;
            case GetOnSet::GetClimateState:
              sendCarServerVehicleActionMessage (BLE_CarServer_VehicleAction::GET_CLIMATE_STATE, 0);
              break;
            case GetOnSet::GetDriveState:
              sendCarServerVehicleActionMessage (BLE_CarServer_VehicleAction::GET_DRIVE_STATE, 0);
              break;
            case GetOnSet::GetClosureState:
              sendCarServerVehicleActionMessage (BLE_CarServer_VehicleAction::GET_CLOSURES_STATE, 0);
              break;
            case GetOnSet::GetSoftwareUpdateState:
              sendCarServerVehicleActionMessage (BLE_CarServer_VehicleAction::GET_SOFTWARE_UPDATE_STATE, 0);
              break;
#ifdef BUILD_SCHEDULES
            case GetOnSet::GetChargeScheduleState:
              sendCarServerVehicleActionMessage (BLE_CarServer_VehicleAction::GET_CHARGE_SCHEDULE_STATE, 0);
              break;
            case GetOnSet::GetPreconditionScheduleState:
              sendCarServerVehicleActionMessage (BLE_CarServer_VehicleAction::GET_PRECONDITION_SCHEDULE_STATE, 0);
              break;
#endif // BUILD_SCHEDULES
            default:
              break; // do nothing
          }
          pop_command_and_tidy_up ();
          return;
        }
        break;
      }
      command_queue_.front() = current_command; // Update the current (front) command
    }
  void TeslaBLEVehicle::process_ble_write_queue()
    {
      if (this->ble_write_queue_.empty())
      {
        return;
      }
      BLETXChunk chunk_ = this->ble_write_queue_.front();
      int gattc_if = this->parent()->get_gattc_if();
      uint16_t conn_id = this->parent()->get_conn_id();
      esp_err_t err = esp_ble_gattc_write_char(gattc_if, conn_id, this->write_handle_, chunk_.data.size(), chunk_.data.data(), chunk_.write_type, chunk_.auth_req);
      if (err)
      {
        ESP_LOGW(TAG, "Error sending write value to BLE gattc server, error=%d", err);
      }
      else
      {
        ESP_LOGV(TAG, "BLE TX: %s", format_hex(chunk_.data.data(), chunk_.data.size()).c_str());
        this->ble_write_queue_.pop();
      }
    }
  void TeslaBLEVehicle::process_ble_read_queue()
    {
      if (this->ble_read_queue_.empty())
      {
        return;
      }
      BLERXChunk chunk_ = this->ble_read_queue_.front();
      ESP_LOGV(TAG, "BLE RX chunk: %s", format_hex(chunk_.buffer.data(), chunk_.buffer.size()).c_str());
      // check we are not overflowing the buffer before appending data
      size_t buffer_len_post_append = chunk_.buffer.size() + this->ble_read_buffer_.size();
      if (buffer_len_post_append > MAX_BLE_MESSAGE_SIZE)
      {
        ESP_LOGE(TAG, "BLE RX: Message length (%d) exceeds max BLE message size", buffer_len_post_append);
        // clear buffer & remove offending chunk otherwise we'll loop forever
        this->ble_read_buffer_.clear();
        this->ble_read_queue_.pop();
        return;
      }
      // Append the new data
      ESP_LOGV(TAG, "BLE RX: Appending new data to read buffer");
      this->ble_read_buffer_.insert(this->ble_read_buffer_.end(), chunk_.buffer.begin(), chunk_.buffer.end());
      this->ble_read_queue_.pop();
      if (this->ble_read_buffer_.size() >= 2)
      {
        int message_length = (this->ble_read_buffer_.front() << 8) | this->ble_read_buffer_.at(1);
        if (this->ble_read_buffer_.size() >= 2 + message_length)
        {
          ESP_LOGD(TAG, "BLE RX: %s", format_hex(this->ble_read_buffer_.data(), this->ble_read_buffer_.size()).c_str());
        }
        else
        {
          ESP_LOGD(TAG, "BLE RX: Buffered chunk, waiting for more data.. (%d/%d): %s", this->ble_read_buffer_.size(), 2 + message_length, format_hex(this->ble_read_buffer_.data(), this->ble_read_buffer_.size()).c_str());
          return;
        }
      }
      else
      {
        ESP_LOGW(TAG, "BLE RX: Not enough data to determine message length");
        return;
      }
      read_queue_message_ = UniversalMessage_RoutableMessage_init_default;
      int return_code = tesla_ble_client_->parseUniversalMessageBLE (this->ble_read_buffer_.data(), this->ble_read_buffer_.size(), &read_queue_message_);
      if (return_code != 0)
      {
        this->ble_read_buffer_.clear();         // This will set the size to 0 
        ESP_LOGW(TAG, "BLE RX: Failed to parse incoming message");
        return; // Parsing has failed so don't add it to the response queue and let the command time out
      }
      ESP_LOGD(TAG, "BLE RX: Parsed UniversalMessage");
      // clear read buffer
      this->ble_read_buffer_.clear();         // This will set the size to 0
      response_queue_.emplace(read_queue_message_);
      return;
    }
  void TeslaBLEVehicle::process_response_queue()
    {
      if (response_queue_.empty())
      {
        return;
      }
      read_queue_message_ = response_queue_.front().message; //response.message;
      response_queue_.pop();
      //log_routable_message (TAG, &message);
      if (not read_queue_message_.has_from_destination)
      {
        ESP_LOGD(TAG, "[x] Dropping message with missing source");
        return;
      }
      if ((read_queue_message_.request_uuid.size != 0) && (read_queue_message_.request_uuid.size != 16))
      {
        ESP_LOGW(TAG, "[x] Dropping message with invalid request UUID length");
        return;
      }
      std::string request_uuid_hex_string = format_hex(read_queue_message_.request_uuid.bytes, read_queue_message_.request_uuid.size);
      const char *request_uuid_hex = request_uuid_hex_string.c_str();
      if (not read_queue_message_.has_to_destination)
      {
        ESP_LOGW(TAG, "[%s] Dropping message with missing destination", request_uuid_hex);
        return;
      }
      switch (read_queue_message_.to_destination.which_sub_destination)
      {
        case UniversalMessage_Destination_domain_tag:
        {
          ESP_LOGD(TAG, "[%s] Dropping message to %s", request_uuid_hex, domain_to_string(read_queue_message_.to_destination.sub_destination.domain));
          return;
        }
        case UniversalMessage_Destination_routing_address_tag:
        {
          // Continue
          ESP_LOGD(TAG, "Continuing message with routing address");
          break;
        }
        default:
        {
          ESP_LOGW(TAG, "[%s] Dropping message with unrecognized destination type, %d", request_uuid_hex, read_queue_message_.to_destination.which_sub_destination);
          return;
        }
      }
      if (read_queue_message_.to_destination.sub_destination.routing_address.size != 16)
      {
        ESP_LOGW(TAG, "[%s] Dropping message with invalid address length", request_uuid_hex);
        return;
      }
      if (read_queue_message_.has_signedMessageStatus)
      {
        if (read_queue_message_.signedMessageStatus.operation_status == UniversalMessage_OperationStatus_E_OPERATIONSTATUS_ERROR)
        {
          /*
          *  Only refresh the session for session-related faults. Other faults (e.g. ERROR_RESPONSE_MTU_EXCEEDED when a navigation route is active) used to
          *  invalidate a perfectly valid session and caused an endless "session invalid -> session info -> auth expired" loop.
          */
          const auto fault = read_queue_message_.signedMessageStatus.signed_message_fault;
          if ((fault == UniversalMessage_MessageFault_E_MESSAGEFAULT_ERROR_INVALID_SIGNATURE)        ||
              (fault == UniversalMessage_MessageFault_E_MESSAGEFAULT_ERROR_INVALID_TOKEN_OR_COUNTER) ||
              (fault == UniversalMessage_MessageFault_E_MESSAGEFAULT_ERROR_INCORRECT_EPOCH)          ||
              (fault == UniversalMessage_MessageFault_E_MESSAGEFAULT_ERROR_TIME_EXPIRED)             ||
              (fault == UniversalMessage_MessageFault_E_MESSAGEFAULT_ERROR_REPEATED_COUNTER)         ||
              (fault == UniversalMessage_MessageFault_E_MESSAGEFAULT_ERROR_UNKNOWN_KEY_ID))
          {
            // reset authentication for domain
            invalidateSession (read_queue_message_.from_destination.sub_destination.domain);
          }
          else
          {
            ESP_LOGW(TAG, "[%s] %s (code %d) is not a session fault: keeping session, dropping command", request_uuid_hex, message_fault_to_string(fault), (int) fault);
            if (!command_queue_.empty())
              pop_command_and_tidy_up();
          }
        }
      }
      if (read_queue_message_.which_payload == UniversalMessage_RoutableMessage_session_info_tag)
      {
        int return_code = this->handleSessionInfoUpdate(read_queue_message_, read_queue_message_.from_destination.sub_destination.domain);
        if (return_code != 0)
        {
          ESP_LOGE(TAG, "Failed to handle session info update");
          return;
        }
        ESP_LOGI(TAG, "[%s] Updated session info for %s", request_uuid_hex, domain_to_string(read_queue_message_.from_destination.sub_destination.domain));
      }
      if (read_queue_message_.has_signedMessageStatus)
      {
        ESP_LOGD(TAG, "Received signed message status from domain %s", domain_to_string(read_queue_message_.from_destination.sub_destination.domain));
        log_message_status(TAG, &read_queue_message_.signedMessageStatus);
        if (read_queue_message_.signedMessageStatus.operation_status == UniversalMessage_OperationStatus_E_OPERATIONSTATUS_ERROR)
        {
          ESP_LOGE(TAG, "Received error message from domain %s", domain_to_string(read_queue_message_.from_destination.sub_destination.domain));
          return;
        }
        else if (read_queue_message_.signedMessageStatus.operation_status == UniversalMessage_OperationStatus_E_OPERATIONSTATUS_WAIT)
        {
          ESP_LOGI(TAG, "Received wait message from domain %s", domain_to_string(read_queue_message_.from_destination.sub_destination.domain));
          return;
        }
        else
        {
          ESP_LOGI(TAG, "Received success message from domain %s", domain_to_string(read_queue_message_.from_destination.sub_destination.domain));
        }
        return;
      }
      if (read_queue_message_.which_payload == UniversalMessage_RoutableMessage_session_info_tag)
      {
        // log error and return if session info is present
        return;
      }
      log_routable_message(TAG, &read_queue_message_);
      switch (read_queue_message_.from_destination.which_sub_destination)
      {
      case UniversalMessage_Destination_domain_tag:
      {
        ESP_LOGD(TAG, "Received message from domain %s", domain_to_string(read_queue_message_.from_destination.sub_destination.domain));
        switch (read_queue_message_.from_destination.sub_destination.domain)
        {
        case UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY:
        {
          VCSEC_FromVCSECMessage vcsec_message = VCSEC_FromVCSECMessage_init_default;
          int return_code = tesla_ble_client_->parseFromVCSECMessage(&read_queue_message_.payload.protobuf_message_as_bytes, &vcsec_message);
          if (return_code != 0)
          {
            ESP_LOGE(TAG, "Failed to parse incoming message");
            return;
          }
          ESP_LOGD(TAG, "Parsed VCSEC message, which_sub_message = %i", vcsec_message.which_sub_message);
          switch (vcsec_message.which_sub_message)
          {
          case VCSEC_FromVCSECMessage_vehicleStatus_tag:
          {
            ESP_LOGD(TAG, "Received vehicle status");
            handleVCSECVehicleStatus(vcsec_message.sub_message.vehicleStatus);
            if (!command_queue_.empty())
            {
              BLECommand current_command = command_queue_.front();
              switch (current_command.domain)
              {
              case UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY:
                if (current_command.state == BLECommandState::WAITING_FOR_RESPONSE)
                {
                  ESP_LOGI(TAG, "[%s] Received vehicle status, command completed", current_command.execute_name.c_str());
                  command_queue_.pop();
                  return;
                }
                break;
              case UniversalMessage_Domain_DOMAIN_INFOTAINMENT:
                switch (current_command.state)
                {
                case BLECommandState::WAITING_FOR_WAKE:
                case BLECommandState::WAITING_FOR_WAKE_RESPONSE:
                  switch (vcsec_message.sub_message.vehicleStatus.vehicleSleepStatus)
                  {
                  case VCSEC_VehicleSleepStatus_E_VEHICLE_SLEEP_STATUS_AWAKE:
                    if (strcmp(current_command.execute_name.c_str(), "wake vehicle") == 0)
                    {
                      ESP_LOGI(TAG, "[%s] Received vehicle status, command completed", current_command.execute_name.c_str());
                      command_queue_.pop();
                      return;
                    }
                    else
                    {
                      ESP_LOGI(TAG, "[%s] Received vehicle status, vehicle is awake", current_command.execute_name.c_str());
                      current_command.state = BLECommandState::WAITING_FOR_INFOTAINMENT_AUTH;
                      current_command.retry_count = 0;
                    }
                    break;
                  default:
                    ESP_LOGD(TAG, "[%s] Received vehicle status, vehicle is not awake", current_command.execute_name.c_str());
                    break;
                  }
                  break;
                case BLECommandState::WAITING_FOR_RESPONSE:
                  if ((strcmp(current_command.execute_name.c_str(), "wake vehicle") == 0) ||
                      (strcmp(current_command.execute_name.c_str(), "data update") == 0))
                  {
                    ESP_LOGI(TAG, "[%s] Received vehicle status, command completed", current_command.execute_name.c_str());
                    command_queue_.pop();
                    return;
                  }
                  else if (strcmp(current_command.execute_name.c_str(), "data update | forced") == 0)
                  {
                    switch (vcsec_message.sub_message.vehicleStatus.vehicleSleepStatus)
                    {
                    case VCSEC_VehicleSleepStatus_E_VEHICLE_SLEEP_STATUS_AWAKE:
                      ESP_LOGI(TAG, "[%s] Received vehicle status, command completed", current_command.execute_name.c_str());
                      command_queue_.pop();
                      return;
                    default:
                      ESP_LOGD(TAG, "[%s] Received vehicle status, infotainment is not awake", current_command.execute_name.c_str());
                      invalidateSession(UniversalMessage_Domain_DOMAIN_INFOTAINMENT);
                      current_command.state = BLECommandState::WAITING_FOR_INFOTAINMENT_AUTH;
                    }
                  }
                  break;
                default:
                  break;
                }
              default:
                break;
              }
              command_queue_.front() = current_command;
            }
            break;
          }
          case VCSEC_FromVCSECMessage_commandStatus_tag:
          {
            ESP_LOGD(TAG, "Received VCSEC command status");
            log_vcsec_command_status(TAG, &vcsec_message.sub_message.commandStatus);
            if (!command_queue_.empty())
            {
              BLECommand current_command = command_queue_.front();
              if (current_command.domain == UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY)
              {
                switch (vcsec_message.sub_message.commandStatus.operationStatus)
                {
                case VCSEC_OperationStatus_E_OPERATIONSTATUS_OK:
                  if (current_command.state == BLECommandState::WAITING_FOR_RESPONSE)
                  {
                    ESP_LOGI(TAG, "[%s] Received VCSEC OK message, command completed", current_command.execute_name.c_str());
                    command_queue_.pop();
                    return;
                  }
                  break;
                case VCSEC_OperationStatus_E_OPERATIONSTATUS_WAIT:
                  if (current_command.state == BLECommandState::WAITING_FOR_RESPONSE)
                  {
                    ESP_LOGW(TAG, "[%s] Received VCSEC WAIT message, requeuing command..", current_command.execute_name.c_str());
                    current_command.last_tx_at = millis();
                    current_command.state = BLECommandState::READY;
                  }
                  break;
                case VCSEC_OperationStatus_E_OPERATIONSTATUS_ERROR:
                  ESP_LOGW(TAG, "[%s] Received VCSEC ERROR message, retrying command..", current_command.execute_name.c_str());
                  if (current_command.state == BLECommandState::WAITING_FOR_RESPONSE)
                  {
                    current_command.state = BLECommandState::READY;
                  }
                  break;
                }
              }
              command_queue_.front() = current_command;
            }
            break;
          }
          case VCSEC_FromVCSECMessage_whitelistInfo_tag:
          {
            ESP_LOGD(TAG, "Received whitelist info");
            break;
          }
          case VCSEC_FromVCSECMessage_whitelistEntryInfo_tag:
          {
            ESP_LOGD(TAG, "Received whitelist entry info");
            break;
          }
          case VCSEC_FromVCSECMessage_nominalError_tag:
          {
            ESP_LOGE(TAG, "Received nominal error");
            ESP_LOGE(TAG, "  error: %s", generic_error_to_string(vcsec_message.sub_message.nominalError.genericError));
            break;
          }
          case 0:
          {
            /*
            *   An empty FromVCSECMessage is how the vehicle acknowledges a successful VCSEC command that has no
            *   specific status to report (e.g. a ClosureMoveRequest), as in Tesla's vehicle-command. Treat it as
            *   completion of a VCSEC command waiting for a response, otherwise the command times out and is resent.
            */
            if (!command_queue_.empty())
            {
              BLECommand current_command = command_queue_.front();
              if ((current_command.domain == UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY) &&
                  (current_command.state == BLECommandState::WAITING_FOR_RESPONSE))
              {
                ESP_LOGI(TAG, "[%s] Received empty VCSEC acknowledgement, command completed", current_command.execute_name.c_str());
                command_queue_.pop();
                if (current_command.execute_name.rfind("move closure", 0) == 0)
                {
                  enqueueVCSECInformationRequest(); // Report the new closure state straight away
                }
                return;
              }
            }
            ESP_LOGD(TAG, "Received empty VCSEC message");
            return;
          }
          default:
          {
            // probably information request with public key
            VCSEC_InformationRequest info_message = VCSEC_InformationRequest_init_default;
            int return_code = tesla_ble_client_->parseVCSECInformationRequest(&read_queue_message_.payload.protobuf_message_as_bytes, &info_message);
            if (return_code != 0)
            {
              ESP_LOGE(TAG, "Failed to parse incoming VSSEC message");
              return;
            }
            ESP_LOGD(TAG, "Parsed VCSEC InformationRequest message");
            // log received public key
            ESP_LOGD(TAG, "InformationRequest public key: %s", format_hex(info_message.key.publicKey.bytes, info_message.key.publicKey.size).c_str());
            return;
          }
          break;
          }
          break;
        }
        case UniversalMessage_Domain_DOMAIN_INFOTAINMENT:
        {
          // Can't get here if read_queue_message_.has_signedMessageStatus is true because that would have been handled above
          UniversalMessage_MessageFault_E fault = UniversalMessage_MessageFault_E_MESSAGEFAULT_ERROR_NONE;
          // pb_decode in parsePayloadCarServerResponse sets the proper defaults so no need for preinitialisation
          // But if pb_decode ever changes may need to revisit
//          int return_code = tesla_ble_client_->parsePayloadCarServerResponse(&read_queue_message_.payload.protobuf_message_as_bytes, &read_queue_message_.sub_sigData.signature_data, 1, fault, &static_carserver_response_);
          int return_code = tesla_ble_client_->parsePayloadCarServerResponse (&read_queue_message_.payload.protobuf_message_as_bytes, &read_queue_message_.sub_sigData.signature_data, read_queue_message_.which_sub_sigData, fault, &static_carserver_response_, read_queue_message_.flags);
          if (return_code != 0)
          {
            ESP_LOGE(TAG, "Failed to parse incoming message");
            return;
          }
          if (fault != UniversalMessage_MessageFault_E_MESSAGEFAULT_ERROR_NONE)
            ESP_LOGW (TAG, "Parsed CarServer.Response but fault code was %s", message_fault_to_string(fault));
            //log_routable_message(TAG, &message);
          log_carserver_response(TAG, &static_carserver_response_);
          if (static_carserver_response_.has_actionStatus && !command_queue_.empty())
          {
            BLECommand current_command = command_queue_.front();
            if (current_command.domain == UniversalMessage_Domain_DOMAIN_INFOTAINMENT)
            {
              switch (static_carserver_response_.actionStatus.result)
              {
              case CarServer_OperationStatus_E_OPERATIONSTATUS_OK:
                handleInfoCarServerResponse (static_carserver_response_);
                if (current_command.state == BLECommandState::WAITING_FOR_RESPONSE)
                {
                  ESP_LOGI(TAG, "[%s] Received CarServer OK message, command completed", current_command.execute_name.c_str());
                  /*
                  *   If command was an action message, then set to request an update for its associated data (not immediately
                  *   in order to give time for the command to complete)
                  */
                  if (get_action_detail(current_command.action).whichMsg == AllowedMsg::VehicleActionMessage)
                  {
                    current_command.state = BLECommandState::WAITING_FOR_GET_POST_SET;
                  }
                  else
                  {
                    command_queue_.pop();
                    return;
                  }
                }
                break;
              case CarServer_OperationStatus_E_OPERATIONSTATUS_ERROR:
                // if charging switch is turned on and reason = "is_charging" it's OK
                // if charging switch is turned off and reason = "is_not_charging" it's OK
                if (static_carserver_response_.actionStatus.has_result_reason)
                {
                  switch (static_carserver_response_.actionStatus.result_reason.which_reason)
                  {
                  case CarServer_ResultReason_plain_text_tag:
                    if ((strcmp(static_carserver_response_.actionStatus.result_reason.reason.plain_text, "is_charging") == 0) ||
                        (strcmp(static_carserver_response_.actionStatus.result_reason.reason.plain_text, "is_not_charging") == 0))
                    {
                      ESP_LOGD(TAG, "[%s] Received charging status: %s", current_command.execute_name.c_str(), static_carserver_response_.actionStatus.result_reason.reason.plain_text);
                      if (current_command.state == BLECommandState::WAITING_FOR_RESPONSE)
                      {
                        ESP_LOGI(TAG, "[%s] Received CarServer OK message, command completed", current_command.execute_name.c_str());
                        command_queue_.pop();
                        return;
                      }
                    }
                    break;
                  default:
                    break;
                  }
                }
                else
                {
                  ESP_LOGE(TAG, "[%s] Received CarServer ERROR message, retrying command..", current_command.execute_name.c_str());
                  if (current_command.state == BLECommandState::WAITING_FOR_RESPONSE)
                  {
                    current_command.state = BLECommandState::READY;
                  }
                }
                break;
              }
            }
            command_queue_.front() = current_command;
          }
          break;
        }
        default:
        {
          ESP_LOGD(TAG, "Received message for %s", domain_to_string(read_queue_message_.to_destination.sub_destination.domain));
          ESP_LOGD(TAG, "Received message from unknown domain %s", domain_to_string(read_queue_message_.from_destination.sub_destination.domain));
          break;
        }
        break;
        }
        break;
      }
      case UniversalMessage_Destination_routing_address_tag:
      {
        ESP_LOGD(TAG, "Received message from routing address");
        break;
      }
      default:
      {
        ESP_LOGD(TAG, "Received message from unknown domain %s", domain_to_string(read_queue_message_.from_destination.sub_destination.domain));
        break;
      }
      break;
      }
    }
  void TeslaBLEVehicle::loop()
    {
      if (!key_ready_ || (this->node_state != espbt::ClientState::ESTABLISHED))
//      if (ble_disconnected_ != BleConnected)
      {
        if (!command_queue_.empty())
          // clear command queue if not connected or on first boot (prevent restore value triggering commands)
          pop_command_and_tidy_up ();
        return;
      }
      process_ble_read_queue();
      process_response_queue();
      process_command_queue();
      process_ble_write_queue();
    }
  void TeslaBLEVehicle::update()
    {
      ESP_LOGD(TAG, "Updating Tesla BLE Vehicle component, command queue size is %d ..", command_queue_.size());
      if (!key_ready_)
      {
         ESP_LOGE (TAG, "No usable private key: use regenerate_key");
         return;
      }
      /*
      *   When the car departs, the node_state is no longer established so the main loop isn't entered and any timeouts in there
      *   are no longer available. Therefore have to handle disconnections outside of the main loop.
      */
      if (ble_disconnected_min_time_ != 0)
      { // Only delay setting to Unknown if not zero
        if ((ble_disconnected_ == BleDisconnected) and ((millis() - ble_disconnected_time_) > ble_disconnected_min_time_))
        { // Only make sensors Unknown if ble disconnected continuously for the configured time
          this->setUnknown ();
          ble_disconnected_ = BleDisconnectedUnknownsSet;
        }
      }
      if (ble_disconnected_ != BleConnected) // While disconnected update duration of disconnection
      {
        publishSensor (NumericSensorId::BleDisconnectedTime, (millis() - ble_disconnected_time_) / 1000);
      }
      if (this->node_state == espbt::ClientState::ESTABLISHED)
//      if (ble_disconnected_ == BleConnected)
      {
        ESP_LOGD(TAG, "Querying vehicle status update..");
        enqueueVCSECInformationRequest();
        /*
        *	INFOTAINMENT data can only be collected when the car is awake, while VCSEC data also when the car is asleep.
        *	Therefore we trigger polling for INFOTAINMENT data under the following circumstances:
        *	- on startup. This might wake the car but we want the entities to have initial values.
        *	- whenever the car wakes up. However, depending on the wake:
        *	  - if the car woke up of its own accord, poll for post_wake_poll_time s every poll_data_period s and allow the car to
        *     go back to sleep.
        *	  - if the car was woken by someone getting in the car (door unlocked or user present), or the car is charging,
        *     then poll continuously at update_interval to have the data as up to date as possible (eg shift state which some people
        *		  want to use to trigger the opening of their electric gate) until the trigger state ends.
        *   - Otherwise we poll the Infotainment system every poll_asleep_period s in case the car was charging, charging then stops
        *     but resumes while the car has been awake continuously (otherwise we would never notice it's charging again). This period
        *     should be chosen to be long enough so that the car will fall asleep if nothing else is happening to keep it awake.
        */
        switch (esp32_just_started_)
        {
        case 2:
          // If the ESP32 has just started and wake on boot wanted, wake car even if already awake to get an initial poll of its data
          if (wake_on_boot_ > 0)
          {
            wakeVehicle(); // wake will cause poll assuming car available
          }
          esp32_just_started_++;
          ESP_LOGI (TAG, "Polling parameters: post_wake_poll_time_ %i, poll_data_period_  %i, poll_asleep_period_ %i, poll_charging_period_  %i, ble_disconnected_min_time_  %i, fast_poll_if_unlocked_ %i, wake_on_boot_ %i",
            post_wake_poll_time_,
            poll_data_period_,
            poll_asleep_period_,
            poll_charging_period_,
            ble_disconnected_min_time_,
            fast_poll_if_unlocked_,
            wake_on_boot_);
          break;
        case 0:
        case 1:
          esp32_just_started_++;
        // Beyond 2 this is no longer relevant
        }
        if (!binary_sensors_[static_cast<size_t>(BinarySensorId::IsAsleep)]->state and previous_asleep_state_) // Remember, true means asleep
        {
          // Car has just woken, also record time it happened so can time out after configured time
          car_just_woken_ = 1;
          car_wake_time_ = millis();
        }
        if (binary_sensors_[static_cast<size_t>(BinarySensorId::IsAsleep)]->state and !previous_asleep_state_) // Car has just gone to sleep
        { // Belt & braces clear poll triggers if car is asleep
          car_is_charging_ = NotCharging;
        }
        previous_asleep_state_ = binary_sensors_[static_cast<size_t>(BinarySensorId::IsAsleep)]->state;

        ESP_LOGI (TAG, "Reading INFOTAINMENT, previous_asleep_state_=%d, car_just_woken_=%d, car_is_charging_=%d, Unlocked=%d, User=%d, fast_poll_if_unlocked_=%d",
                  previous_asleep_state_, car_just_woken_, car_is_charging_, binary_sensors_[static_cast<size_t>(BinarySensorId::IsUnlocked)]->state, binary_sensors_[static_cast<size_t>(BinarySensorId::IsUserPresent)]->state, fast_poll_if_unlocked_);
        
        //if (car_just_woken_ or OneOffUpdate or car_is_charging_ or this->is_unlocked_->state or this->is_user_present_->state)
        if (one_off_update_ or (binary_sensors_[static_cast<size_t>(BinarySensorId::IsUnlocked)]->state and (fast_poll_if_unlocked_ > 0)) or binary_sensors_[static_cast<size_t>(BinarySensorId::IsUserPresent)]->state)
        { // For these fastest poll rate is used
          do_poll_ = true;
        }
        else if (car_is_charging_ != NotCharging)
        { // otherwise charging polls have priority
          if (car_is_charging_ == ChargingJustStarted)
          { // Do a poll as soon as notice car is charging
            do_poll_ = true;
            car_is_charging_ = ChargingOngoing;
          }
          else if (((millis() - last_infotainment_poll_time_) > poll_charging_period_))
          { // subsequent polls on the configured repeat period
            do_poll_ = true;
          }
        }
        else if (car_just_woken_ != 0)
        { // Just woken polls lower priority
          if (car_just_woken_ == 1)
          { // Do a poll as soon as the car awakes
            do_poll_ = true;
            car_just_woken_ = 2;
          }
          else if ((millis() - last_infotainment_poll_time_) > poll_data_period_)
          { // subsequent polls on the configured repeat period
            do_poll_ = true;
          }
        }
        else if (poll_asleep_period_ != 0)
        { // Try slower polls even when car is asleep unless set to 0
          if ((millis() - last_infotainment_poll_time_) > poll_asleep_period_)
          {
            do_poll_ = true;
          }
        }
        if (do_poll_)
        {
          // Start retrieval of data from car. Each data type has its own frequency.
          last_infotainment_poll_time_ = millis();
          if ((number_updates_since_connection_ % get_action_detail(BLE_CarServer_VehicleAction::GET_CHARGE_STATE).numberUpdatesBetweenGets) == 0)
            sendCarServerVehicleActionMessage (BLE_CarServer_VehicleAction::GET_CHARGE_STATE, 0);
          if ((number_updates_since_connection_ % get_action_detail(BLE_CarServer_VehicleAction::GET_DRIVE_STATE).numberUpdatesBetweenGets) == 0)
            sendCarServerVehicleActionMessage (BLE_CarServer_VehicleAction::GET_DRIVE_STATE, 0);
          if ((number_updates_since_connection_ % get_action_detail(BLE_CarServer_VehicleAction::GET_CLIMATE_STATE).numberUpdatesBetweenGets) == 0)
            sendCarServerVehicleActionMessage (BLE_CarServer_VehicleAction::GET_CLIMATE_STATE, 0);
          if ((number_updates_since_connection_ % get_action_detail(BLE_CarServer_VehicleAction::GET_CLOSURES_STATE).numberUpdatesBetweenGets) == 0)
            sendCarServerVehicleActionMessage (BLE_CarServer_VehicleAction::GET_CLOSURES_STATE, 0);
          if ((number_updates_since_connection_ % get_action_detail(BLE_CarServer_VehicleAction::GET_TYRES_STATE).numberUpdatesBetweenGets) == 0)
            sendCarServerVehicleActionMessage (BLE_CarServer_VehicleAction::GET_TYRES_STATE, 0);
          if ((number_updates_since_connection_ % get_action_detail(BLE_CarServer_VehicleAction::GET_SOFTWARE_UPDATE_STATE).numberUpdatesBetweenGets) == 0)
            sendCarServerVehicleActionMessage (BLE_CarServer_VehicleAction::GET_SOFTWARE_UPDATE_STATE, 0);
          if ((car_just_woken_ != 0) and ((millis() - car_wake_time_) > post_wake_poll_time_))
          {
            car_just_woken_ = 0;
          }
          one_off_update_ = false; // Clear once a single cycle of data collection completed
          do_poll_ = false;
          number_updates_since_connection_++;
        }
        return;
      }
    }
  int TeslaBLEVehicle::nvs_save_session_info(const Signatures_SessionInfo &session_info, const UniversalMessage_Domain domain)
    {
      ESP_LOGD(TAG, "Storing updated session info in NVS for domain %s", domain_to_string(domain));
      const char *nvs_key = (domain == UniversalMessage_Domain_DOMAIN_INFOTAINMENT) ? nvs_key_infotainment : nvs_key_vcsec;

      // Estimate required buffer size
      size_t session_info_encode_buffer_size = Signatures_SessionInfo_size + 10; // Add some padding
      std::vector<pb_byte_t> session_info_encode_buffer(session_info_encode_buffer_size);

      // Encode session info into protobuf message
      int return_code = TeslaBLE::pb_encode_fields(session_info_encode_buffer.data(), &session_info_encode_buffer_size, Signatures_SessionInfo_fields, &session_info);
      if (return_code != 0)
      {
        ESP_LOGE(TAG, "Failed to encode session info for domain %s. Error code: %d", domain_to_string(domain), return_code);
        return return_code;
      }
      ESP_LOGD(TAG, "Session info encoded to %d bytes for domain %s", session_info_encode_buffer_size, domain_to_string(domain));
      ESP_LOGD(TAG, "Session info: %s", format_hex(session_info_encode_buffer.data(), session_info_encode_buffer_size).c_str());

      // Store encoded session info in NVS
      esp_err_t err = nvs_set_blob(this->storage_handle_, nvs_key, session_info_encode_buffer.data(), session_info_encode_buffer_size);
      if (err != ESP_OK)
      {
        ESP_LOGE(TAG, "Failed to set %s key in storage: %s", domain_to_string(domain), esp_err_to_name(err));
        return static_cast<int>(err);
      }
      // Commit the changes to NVS
      err = nvs_commit(this->storage_handle_);
      if (err != ESP_OK)
      {
        ESP_LOGE(TAG, "Failed to commit storage for domain %s: %s", domain_to_string(domain), esp_err_to_name(err));
        return static_cast<int>(err);
      }

      ESP_LOGD(TAG, "Successfully saved session info for domain %s", domain_to_string(domain));
      return 0;
    }
  int TeslaBLEVehicle::nvs_load_session_info(Signatures_SessionInfo *session_info, const UniversalMessage_Domain domain)
    {
      if (session_info == nullptr)
      {
        ESP_LOGE(TAG, "Invalid session_info pointer");
        return 1;
      }
      const std::string nvs_key = (domain == UniversalMessage_Domain_DOMAIN_INFOTAINMENT) ? nvs_key_infotainment : nvs_key_vcsec;
      size_t required_session_info_size = 0;
      esp_err_t err = nvs_get_blob(this->storage_handle_, nvs_key.c_str(), nullptr, &required_session_info_size);
      if (err != ESP_OK)
      {
        ESP_LOGE(TAG, "Failed to read %s key size from storage: %s", domain_to_string(domain), esp_err_to_name(err));
        return 1;
      }
      std::vector<uint8_t> session_info_protobuf(required_session_info_size);
      err = nvs_get_blob(this->storage_handle_, nvs_key.c_str(), session_info_protobuf.data(), &required_session_info_size);
      if (err != ESP_OK)
      {
        ESP_LOGE(TAG, "Failed to read %s key data from storage: %s", domain_to_string(domain), esp_err_to_name(err));
        return 1;
      }
      ESP_LOGI(TAG, "Loaded %s session info from NVS", domain_to_string(domain));
      ESP_LOGD(TAG, "Session info: %s", format_hex(session_info_protobuf.data(), required_session_info_size).c_str());
      pb_istream_t stream = pb_istream_from_buffer(session_info_protobuf.data(), required_session_info_size);
      if (!pb_decode(&stream, Signatures_SessionInfo_fields, session_info))
      {
        ESP_LOGE(TAG, "Failed to decode session info response: %s", PB_GET_ERROR(&stream));
        return 1;
      }
      log_session_info(TAG, session_info);
      auto session = tesla_ble_client_->getPeer(domain);
      session->updateSession(session_info);
      return 0;
    }
  int TeslaBLEVehicle::generateAndStoreKey()
    {
      int rc = tesla_ble_client_->createPrivateKey();
      if (rc != 0)
      {
        ESP_LOGE(TAG, "Failed to create private key");
        return rc;
      }
      unsigned char pem[PRIVATE_KEY_SIZE];
      size_t pem_len = 0;
      rc = tesla_ble_client_->getPrivateKey(pem, sizeof(pem), &pem_len);
      if ((rc != 0) || (pem_len == 0))
      {
        ESP_LOGE(TAG, "Failed to export private key (%d)", rc);
        return rc ? rc : 1;
      }
      // Prove the PEM can be read back before it replaces anything
      rc = tesla_ble_client_->loadPrivateKey(pem, pem_len);
      if (rc != 0)
      {
        ESP_LOGE(TAG, "New key failed round-trip check, not saved");
        return rc;
      }
      esp_err_t err = nvs_set_blob(this->storage_handle_, "private_key", pem, pem_len);
      if (err == ESP_OK)
        err = nvs_commit(this->storage_handle_);
      if (err != ESP_OK)
      {
        ESP_LOGE(TAG, "Failed to save key: %s", esp_err_to_name(err));
        return 1;
      }
      // Old sessions are no longer valid with a new key, so clear them from NVS and the client
      invalidateSession (UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY);
      invalidateSession (UniversalMessage_Domain_DOMAIN_INFOTAINMENT);
      nvs_erase_key (this->storage_handle_, nvs_key_vcsec);
      nvs_erase_key (this->storage_handle_, nvs_key_infotainment);
      nvs_commit (this->storage_handle_);
      return 0;
    }
  int TeslaBLEVehicle::nvs_initialize_private_key()
    {
      size_t size = 0;
      esp_err_t err = nvs_get_blob(this->storage_handle_, "private_key", nullptr, &size);
      if (err == ESP_ERR_NVS_NOT_FOUND)
      {
        ESP_LOGI(TAG, "No private key stored, creating one");
        return generateAndStoreKey();
      }
      if (err != ESP_OK)
      {
        ESP_LOGE(TAG, "Could not read private key: %s", esp_err_to_name(err));
        return 1;
      }
      if (size == 0)
      {
        ESP_LOGE(TAG, "Stored private key is empty, use regenerate_key");
        return 1;
      }
      std::vector<unsigned char> buf(size);
      err = nvs_get_blob(this->storage_handle_, "private_key", buf.data(), &size);
      if (err != ESP_OK) { ESP_LOGE(TAG, "Failed read private key: %s", esp_err_to_name(err)); return 1; }
      int rc = tesla_ble_client_->loadPrivateKey(buf.data(), size);
      if (rc != 0) { ESP_LOGE(TAG, "Stored private key cannot be loaded"); return rc; }
      ESP_LOGI(TAG, "Private key loaded successfully");
      return 0;
    }
  void TeslaBLEVehicle::set_vin(const char *vin)
    {
      tesla_ble_client_->setVIN(vin);
    }
  void TeslaBLEVehicle::set_compression (const std::string &compression)
    {
      if (compression == "zlib")
        tesla_ble_client_->setCompressionMode (TeslaBLE::CompressionMode::ZLIB);
      else
        tesla_ble_client_->setCompressionMode(TeslaBLE::CompressionMode::NONE);
    }
    void TeslaBLEVehicle::load_polling_parameters (const int post_wake_poll_time, const int poll_data_period,
                                                   const int poll_asleep_period, const int poll_charging_period,
                                                   const int ble_disconnected_min_time, const int fast_poll_if_unlocked,
                                                   const int wake_on_boot, const int allow_setting_schedules)
    {
      // All timings are in milliseconds
      post_wake_poll_time_ = post_wake_poll_time * 1000;
      poll_data_period_ = poll_data_period * 1000;
      poll_asleep_period_ = poll_asleep_period * 1000;
      poll_charging_period_ = poll_charging_period * 1000;
      ble_disconnected_min_time_ = ble_disconnected_min_time * 1000;
      fast_poll_if_unlocked_ = fast_poll_if_unlocked;
      wake_on_boot_ = wake_on_boot;
      allow_setting_schedules_ = allow_setting_schedules;
    }
  void TeslaBLEVehicle::regenerateKey()
    {
      ESP_LOGI(TAG, "Regenerating key");
      key_ready_ = false;
      if (generateAndStoreKey() != 0)
      {
        ESP_LOGE(TAG, "Regenerate failed; stored key unchanged, reboot to reload it");
        return;
      }
      key_ready_ = true;
      this->status_clear_error();
      ESP_LOGI(TAG, "Private key successfully created");
    }
  int TeslaBLEVehicle::startPair()
    {
      ESP_LOGI(TAG, "Starting pairing");
      ESP_LOGI(TAG, "Not authenticated yet, building whitelist message");
      unsigned char whitelist_message_buffer[VCSEC_ToVCSECMessage_size];
      size_t whitelist_message_length = 0;
      // Role is set by the key_role option (default driver). ROLE_CHARGING_MANAGER cannot unlock or drive the car.
      // Wake was originally not supported for it (works on current firmware, older firmware may reject it):
      // https://github.com/teslamotors/vehicle-command/issues/232#issuecomment-2181503570
      if (this->key_role_ == Keys_Role_ROLE_CHARGING_MANAGER)
      {
        ESP_LOGI(TAG, "Requesting key role: charging manager (no unlock/drive)");
      }
      else
      {
        ESP_LOGI(TAG, "Requesting key role: driver");
      }
      int return_code = tesla_ble_client_->buildWhiteListMessage(this->key_role_, VCSEC_KeyFormFactor_KEY_FORM_FACTOR_CLOUD_KEY, whitelist_message_buffer, &whitelist_message_length);
      if (return_code != 0)
      {
        ESP_LOGE(TAG, "Failed to build whitelist message");
        return return_code;
      }
      ESP_LOGV(TAG, "Whitelist message length: %d", whitelist_message_length);
      return_code = writeBLE(whitelist_message_buffer, whitelist_message_length, ESP_GATT_WRITE_TYPE_NO_RSP, ESP_GATT_AUTH_REQ_NONE);
      if (return_code != 0)
      {
        ESP_LOGE(TAG, "Failed to send whitelist message");
        return return_code;
      }
      ESP_LOGI(TAG, "Please tap your card on the reader now..");
      return 0;
    }
  int TeslaBLEVehicle::sendSessionInfoRequest(UniversalMessage_Domain domain)
    {
      unsigned char message_buffer[UniversalMessage_RoutableMessage_size];
      size_t message_length = 0;
      int return_code = tesla_ble_client_->buildSessionInfoRequestMessage(domain, message_buffer, &message_length);
      if (return_code != 0)
      {
        ESP_LOGE(TAG, "Failed to build whitelist message");
        return return_code;
      }
      return_code = writeBLE(message_buffer, message_length, ESP_GATT_WRITE_TYPE_NO_RSP, ESP_GATT_AUTH_REQ_NONE);
      if (return_code != 0)
      {
        ESP_LOGE(TAG, "Failed to send SessionInfoRequest");
        return return_code;
      }
      return 0;
    }
  int TeslaBLEVehicle::writeBLE(
        const unsigned char *message_buffer, size_t message_length,
        esp_gatt_write_type_t write_type, esp_gatt_auth_req_t auth_req)
    {
      ESP_LOGD(TAG, "BLE TX: %s", format_hex(message_buffer, message_length).c_str());
      // BLE MTU is 23 bytes, so we need to split the message into chunks (20 bytes as in vehicle_command)
      for (size_t i = 0; i < message_length; i += BLOCK_LENGTH)
      {
        size_t chunkLength = std::min(static_cast<size_t>(BLOCK_LENGTH), message_length - i);
        std::vector<unsigned char> chunk(message_buffer + i, message_buffer + i + chunkLength);

        // add to write queue
        this->ble_write_queue_.emplace(chunk, write_type, auth_req);
      }
      ESP_LOGD(TAG, "BLE TX: Added to write queue.");
      return 0;
    }
  int TeslaBLEVehicle::sendVCSECActionMessage(VCSEC_RKEAction_E action)
    {
      ESP_LOGD(TAG, "Building sendVCSECActionMessage");
      size_t action_message_buffer_length = 0;
      int return_code = tesla_ble_client_->buildVCSECActionMessage(action, static_message_buffer_, &action_message_buffer_length);
      if (return_code != 0)
      {
        if (return_code == TeslaBLE::TeslaBLE_Status_E_ERROR_INVALID_SESSION)
        {
          auto session = tesla_ble_client_->getPeer(UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY);
          invalidateSession(UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY);
        }
        ESP_LOGE(TAG, "Failed to build action message");
        return return_code;
      }
      return_code = writeBLE(static_message_buffer_, action_message_buffer_length, ESP_GATT_WRITE_TYPE_NO_RSP, ESP_GATT_AUTH_REQ_NONE);
      if (return_code != 0)
      {
        ESP_LOGE(TAG, "Failed to send action message");
        return return_code;
      }
      return 0;
    }
  int TeslaBLEVehicle::sendVCSECClosureMoveRequestMessage (int moveWhat, VCSEC_ClosureMoveType_E moveType)
    {
      ESP_LOGD(TAG, "Building sendVCSECClosureMoveRequestMessage");
      size_t action_message_buffer_length = 0;
      VCSEC_ClosureMoveRequest closureMoveRequest = VCSEC_ClosureMoveRequest_init_default; // initialise to do nothing on all
      switch (moveWhat)
      { // For the requested item, change the do nothing to do something
        case VCSEC_ClosureMoveRequest_rearTrunk_tag:
          closureMoveRequest.rearTrunk = moveType;
          break;
        case VCSEC_ClosureMoveRequest_frontTrunk_tag:
          closureMoveRequest.frontTrunk = moveType;
          break;
        case VCSEC_ClosureMoveRequest_chargePort_tag:
          closureMoveRequest.chargePort = moveType;
          break;
        case VCSEC_ClosureMoveRequest_frontDriverDoor_tag:
          closureMoveRequest.frontDriverDoor = moveType;
          break;
        default:
          ESP_LOGE (TAG, "Unhandled moveWhat requested %d", moveWhat);
          return 1;
      }
      int return_code = tesla_ble_client_->buildVCSECClosureMoveRequestMessage (closureMoveRequest, static_message_buffer_, &action_message_buffer_length);
      if (return_code != 0)
      {
        if (return_code == TeslaBLE::TeslaBLE_Status_E_ERROR_INVALID_SESSION)
        {
          auto session = tesla_ble_client_->getPeer(UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY);
          invalidateSession (UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY);
        }
        ESP_LOGE (TAG, "Failed to build ClosureMoveRequest message");
        return return_code;
      }
      return_code = writeBLE(static_message_buffer_, action_message_buffer_length, ESP_GATT_WRITE_TYPE_NO_RSP, ESP_GATT_AUTH_REQ_NONE);
      if (return_code != 0)
      {
        ESP_LOGE (TAG, "Failed to send ClosureMoveRequest message");
        return return_code;
      }
      return 0;
    }
  void TeslaBLEVehicle::placeAtFrontOfQueue (UniversalMessage_Domain domain,
                                               std::function<int()> execute,
                                               std::string execute_name,
                                               BLE_CarServer_VehicleAction action)
    /*
    *   Places a new action command into command_queue_ ahead of any idle non-action (polling)
    *   commands, while keeping action commands in strict FIFO order (new action commands go
    *   behind any already-queued action commands).
    *
    *   Since all action commands are queued via this function, any existing action commands are
    *   already grouped at the front of the queue, followed by non-action polling commands.
    *   Therefore, we only need to find the first idle non-action command and insert the new
    *   action command immediately before it.
    *
    *   Because std::queue only supports popping from the front and pushing to the back, we
    *   cycle through the existing queue elements one full rotation (popping from the front and
    *   pushing to the back) and emplace the new command just before re-pushing the first idle
    *   non-action command we encounter.
    */
    {
      if (command_queue_.empty())
      { // Queue is empty, place new command and nothing more to do
        command_queue_.emplace (domain, execute, execute_name, action);
        return;
      }
      // Helper to identify whether a queued command is an action command (true) or a background poll (false)
      auto is_action_cmd = [this](const BLECommand &c) {
        // Infotainment VehicleActionMessage commands (e.g. climate, seat heaters, charging, etc.)
        if ((c.action != BLE_CarServer_VehicleAction::DO_NOTHING) &&
            (c.action < BLE_CarServer_VehicleAction::_COUNT) &&
            (get_action_detail(c.action).whichMsg == AllowedMsg::VehicleActionMessage))
          return true;
        // VCSEC security actions (wake, lock, unlock), excluding background "data update" status polls
        if ((c.domain == UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY) &&
            (c.execute_name != "data update"))
          return true;
        // Charge schedule action (which does not use a BLE_CarServer_VehicleAction enum value)
        if (c.execute_name == "set_charge_schedule")
          return true;
        return false;
      };
      size_t original_size = command_queue_.size();
      bool inserted = false;
      // Rotate all existing elements from front to back to preserve their relative order
      for (size_t i = 0; i < original_size; i++)
      {
        BLECommand moving_command = command_queue_.front();
        command_queue_.pop();
        /*
        *   If we haven't inserted the new command yet, check if moving_command is the first idle non-action command. (If a command
        *   at the front is already in progress, its state != IDLE, so it stays ahead of the new command to finish executing.)
        *   Any existing action commands will have is_action_cmd() == true and will also stay ahead of the new command.
        */
        if (!inserted && (moving_command.state == BLECommandState::IDLE) && !is_action_cmd(moving_command))
        {
          // Insert the new action command immediately before the first idle non-action command
          command_queue_.emplace (domain, execute, execute_name, action);
          inserted = true;
        }
        // Re-push the existing command to the back as part of the full queue rotation
        command_queue_.push(moving_command);
      }
      /*
      *   If the queue only contained action commands (or an in-progress command with no idle non-action commands behind it), we 
      *   won't find a non-action command to insert before, so append the new action command at the back (behind existing actions).
      */
      if (!inserted)
      {
        command_queue_.emplace (domain, execute, execute_name, action);
      }
    }
  int TeslaBLEVehicle::wakeVehicle()
    {
      ESP_LOGI(TAG, "Waking vehicle");
      if (binary_sensors_[static_cast<size_t>(BinarySensorId::IsAsleep)]->state == false)
      {
        ESP_LOGI(TAG, "Vehicle is already awake");
        return 0;
      }
      // enqueue command
      ESP_LOGI(TAG, "Adding wakeVehicle command to queue");
        placeAtFrontOfQueue (UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY,
          [this]()
          {
            int return_code = this->sendVCSECActionMessage(VCSEC_RKEAction_E_RKE_ACTION_WAKE_VEHICLE);
            if (return_code != 0)
            {
              ESP_LOGE(TAG, "Failed to send wake command");
              return return_code;
            }
            return 0;
          },
          "wake vehicle");
      return 0;
    }
  int TeslaBLEVehicle::lockVehicle (VCSEC_RKEAction_E lock)
    {
      static std:: string lock_command;
      // enqueue command
      switch (lock)
      {
        case VCSEC_RKEAction_E_RKE_ACTION_UNLOCK:
          lock_command = "unlock vehicle";
          break;
        case VCSEC_RKEAction_E_RKE_ACTION_LOCK:
          lock_command = "lock vehicle";
          break;
        default:
          ESP_LOGE(TAG, "Invalid lock request");
          return -1;
      }
      ESP_LOGI(TAG, "Adding %s command to queue", lock_command.c_str());
      placeAtFrontOfQueue (UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY, 
        [this, lock]()
        {
          int return_code = this->sendVCSECActionMessage(lock);
          if (return_code != 0)
          {
            ESP_LOGE(TAG, "Failed to send lock command");
            return return_code;
          }
          return 0;
        },
        lock_command);
      return 0;
    }
  void TeslaBLEVehicle::publishBinaryClosureState (BinarySensorId sensor, VCSEC_ClosureState_E state)
    {
      switch (state)
      {
        case VCSEC_ClosureState_E_CLOSURESTATE_CLOSED:
          publishSensor (sensor, false);
          break;
        case VCSEC_ClosureState_E_CLOSURESTATE_OPEN:
        case VCSEC_ClosureState_E_CLOSURESTATE_AJAR:
        case VCSEC_ClosureState_E_CLOSURESTATE_OPENING:
        case VCSEC_ClosureState_E_CLOSURESTATE_CLOSING:
        case VCSEC_ClosureState_E_CLOSURESTATE_FAILED_UNLATCH:
          publishSensor (sensor, true);
          break;
        case VCSEC_ClosureState_E_CLOSURESTATE_UNKNOWN:
        default:
          break; // Leave the last known state
      }
    }
  int TeslaBLEVehicle::moveClosure (int moveWhat, VCSEC_ClosureMoveType_E moveType)
    /*
    *   Queues a VCSEC ClosureMoveRequest (trunk, frunk, charge port, driver door) instead of writing it straight to BLE. Using the
    *   command queue means the VCSEC session is validated/refreshed before sending and the command is retried on a VCSEC ERROR/WAIT
    *   status or timeout. Without this, the first request after a session has gone stale (eg the car is asleep) is silently dropped.
    */
    {
      const char *what;
      switch (moveWhat)
      {
        case VCSEC_ClosureMoveRequest_rearTrunk_tag:
          what = "rear trunk";
          break;
        case VCSEC_ClosureMoveRequest_frontTrunk_tag:
          what = "front trunk";
          break;
        case VCSEC_ClosureMoveRequest_chargePort_tag:
          what = "charge port";
          break;
        case VCSEC_ClosureMoveRequest_frontDriverDoor_tag:
          what = "driver door";
          break;
        default:
          ESP_LOGE (TAG, "Invalid closure move request %d", moveWhat);
          return -1;
      }
      const char *how;
      switch (moveType)
      {
        case VCSEC_ClosureMoveType_E_CLOSURE_MOVE_TYPE_OPEN:
          how = "open";
          break;
        case VCSEC_ClosureMoveType_E_CLOSURE_MOVE_TYPE_CLOSE:
          how = "close";
          break;
        case VCSEC_ClosureMoveType_E_CLOSURE_MOVE_TYPE_MOVE:
          how = "move";
          break;
        case VCSEC_ClosureMoveType_E_CLOSURE_MOVE_TYPE_STOP:
          how = "stop";
          break;
        default:
          how = "none";
          break;
      }
      std::string command_name = std::string ("move closure ") + what + " " + how;
      ESP_LOGI (TAG, "Adding %s command to queue", command_name.c_str());
      placeAtFrontOfQueue (UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY,
        [this, moveWhat, moveType]()
        {
          int return_code = this->sendVCSECClosureMoveRequestMessage (moveWhat, moveType);
          if (return_code != 0)
          {
            ESP_LOGE (TAG, "Failed to send closure move request");
            return return_code;
          }
          return 0;
        },
        command_name);
      return 0;
    }
  int TeslaBLEVehicle::sendVCSECInformationRequest()
    {
      ESP_LOGD(TAG, "Building sendVCSECInformationRequest");
      size_t message_length = 0;
      int return_code = tesla_ble_client_->buildVCSECInformationRequestMessage(VCSEC_InformationRequestType_INFORMATION_REQUEST_TYPE_GET_STATUS, static_message_buffer_, &message_length);
      if (return_code != 0)
      {
        ESP_LOGE(TAG, "Failed to build VCSECInformationRequestMessage");
        return return_code;
      }

      return_code = writeBLE(static_message_buffer_, message_length, ESP_GATT_WRITE_TYPE_NO_RSP, ESP_GATT_AUTH_REQ_NONE);
      if (return_code != 0)
      {
        ESP_LOGE(TAG, "Failed to send VCSECInformationRequestMessage");
        return return_code;
      }
      return 0;
    }
  void TeslaBLEVehicle::enqueueVCSECInformationRequest(bool force)
    {
      ESP_LOGD(TAG, "Enqueueing VCSECInformationRequest");
      std::string action_str = "data update";
      if (force)
      {
        one_off_update_ = true;
        number_updates_since_connection_ = 0; // Ensures a one off update reads everything
        action_str = "data update | forced";
      }
      command_queue_.emplace(
          force ? UniversalMessage_Domain_DOMAIN_INFOTAINMENT : UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY, [this]()
          {
        int return_code = this->sendVCSECInformationRequest();
        if (return_code != 0)
        {
          ESP_LOGE(TAG, "Failed to send VCSECInformationRequest");
          return return_code;
        }
        return 0; },
          action_str);
    }
    void TeslaBLEVehicle::setUnknown ()
    {
      for (auto* s : numeric_sensors_)
        if (s) s->publish_state(NAN);
      for (auto* s : text_sensors_)
        if (s) s->publish_state("Unknown");
      for (auto* s : binary_sensors_)
        if (s) s->invalidate_state();
      if (cabin_overheat_select_)
        cabin_overheat_select_->publish_state("Unknown");
      if (cabin_overheat_temp_select_)
        cabin_overheat_temp_select_->publish_state("Unknown");
      if (seat_heater_front_left_select_)
        seat_heater_front_left_select_->publish_state("Unknown");
      if (seat_heater_front_right_select_)
        seat_heater_front_right_select_->publish_state("Unknown");
      if (seat_heater_rear_left_select_)
        seat_heater_rear_left_select_->publish_state("Unknown");
      if (seat_heater_rear_center_select_)
        seat_heater_rear_center_select_->publish_state("Unknown");
      if (seat_heater_rear_right_select_)
        seat_heater_rear_right_select_->publish_state("Unknown");
      if (climate_ != nullptr)
        climate_->set_unknown();
      infotainment_state_unknown_ = true;
    }
  int TeslaBLEVehicle::sendCarServerVehicleActionMessage(BLE_CarServer_VehicleAction action, int param, uint64_t long_param)
    /*
    *   Causes the appropriate message to be built using the ACTION_SPECIFICS table.
    */
    {
      if (get_action_detail(action).localActionDef != action)
      {
        ESP_LOGE (TAG, "[%s] Action requested %d not that in specifics %d", get_action_detail(action).action_str, to_underlying (action), to_underlying (get_action_detail (action).localActionDef));
        return 1;
      }
      /*
      *   If this is a VehicleActionMessage message, we want it as near the front of the queue as possible (the first command
      *   might be in progress so it needs to be just behind that).
      */
      std::string action_str;
      action_str = get_action_detail(action).action_str;
      std::function<int()> execute_cmd;
      execute_cmd = [this, action, action_str, param, long_param]()
        {
          size_t message_length = 0;
          int return_code = 0;
          ESP_LOGI(TAG, "[%s] Building message..", action_str.c_str());
          //if (ACTION_SPECIFICS[action].whichMsg == GetVehicleDataMessage)
          switch (get_action_detail(action).whichMsg)
          {
            case AllowedMsg::GetVehicleDataMessage:
            // Need to create a get vehicle data message
              return_code = actions_buildCarServerGetVehicleDataMessage (static_message_buffer_, &message_length, get_action_detail(action).actionTag);
              break;
            case AllowedMsg::VehicleActionMessage:
            // Need to create a vehicle action message
              return_code = actions_buildCarServerVehicleActionMessage (static_cast<int32_t>(param), static_message_buffer_, &message_length, get_action_detail(action).actionTag, long_param);
              if ((action == BLE_CarServer_VehicleAction::SET_CHARGING_SWITCH) and (param == 1))
              { // If charging has been requested, enable continuous polling
                car_is_charging_ = ChargingJustStarted; //true;
              }
              break;
            default:
              ESP_LOGE(TAG, "Invalid action: %d", static_cast<int>(action));
              return 1;
          }
          if (return_code != 0)
          {
            ESP_LOGE(TAG, "[%s] Failed to build message", action_str.c_str());
            auto session = tesla_ble_client_->getPeer(UniversalMessage_Domain_DOMAIN_INFOTAINMENT);
            if (return_code == TeslaBLE::TeslaBLE_Status_E_ERROR_INVALID_SESSION)
            {
              invalidateSession(UniversalMessage_Domain_DOMAIN_INFOTAINMENT);
            }
            return return_code;
          }
          return_code = writeBLE(static_message_buffer_, message_length, ESP_GATT_WRITE_TYPE_NO_RSP, ESP_GATT_AUTH_REQ_NONE);
          if (return_code != 0)
          {
            ESP_LOGE(TAG, "[%s] Failed to send message", action_str.c_str());
            return return_code;
          }
          return 0;
        };
      ESP_LOGI(TAG, "[%s] Adding command to queue (param=%d)", action_str.c_str(), static_cast<int>(param));
      if (get_action_detail(action).whichMsg == AllowedMsg::VehicleActionMessage)
      {
        placeAtFrontOfQueue (UniversalMessage_Domain_DOMAIN_INFOTAINMENT, execute_cmd, action_str, action);
      }
      else
      { // No priority so put it at the back
        command_queue_.emplace(UniversalMessage_Domain_DOMAIN_INFOTAINMENT, execute_cmd, action_str, action);
      }
      return 0;
    }
  int TeslaBLEVehicle::handleSessionInfoUpdate(const UniversalMessage_RoutableMessage& message, UniversalMessage_Domain domain)
    {
      const char* domain_str = domain_to_string(domain);
      ESP_LOGD(TAG, "Received session info update from domain %s", domain_str);
      auto session = tesla_ble_client_->getPeer(domain);
      if (!session)
      {
        ESP_LOGE(TAG, "No session found for domain %s", domain_str);
        return -1;
      }
      // parse session info
      Signatures_SessionInfo session_info = Signatures_SessionInfo_init_default;
      int return_code = tesla_ble_client_->parsePayloadSessionInfo (const_cast<UniversalMessage_RoutableMessage_session_info_t*>(&message.payload.session_info), &session_info);
      if (return_code != 0)
      {
        ESP_LOGE(TAG, "Failed to parse session info response");
        return return_code;
      }
      log_session_info(TAG, &session_info);
      switch (session_info.status)
      {
      case Signatures_Session_Info_Status_SESSION_INFO_STATUS_OK:
        ESP_LOGD(TAG, "Session is valid: key paired with vehicle");
        break;
      case Signatures_Session_Info_Status_SESSION_INFO_STATUS_KEY_NOT_ON_WHITELIST:
        ESP_LOGE(TAG, "Session is invalid: Key not on whitelist");
        return 1;
      };
      ESP_LOGD(TAG, "Updating session info..");
      return_code = session->updateSession(&session_info);
      if (return_code != 0)
      {
        ESP_LOGE(TAG, "Failed to update session info");
        return return_code;
      }
      // save session info to NVS
      return_code = nvs_save_session_info(session_info, domain);
      if (return_code != 0)
      {
        ESP_LOGE(TAG, "Failed to save %s session info to NVS", domain_str);
      }
      if (!command_queue_.empty())
      {
        BLECommand current_command = command_queue_.front();
        if ((domain == UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY) &&
            (current_command.state == BLECommandState::WAITING_FOR_VCSEC_AUTH_RESPONSE))
        {
          switch (current_command.domain)
          {
          case UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY:
            ESP_LOGV(TAG, "[%s] VCSEC authenticated, ready to execute", current_command.execute_name.c_str());
            current_command.state = BLECommandState::READY;
            current_command.retry_count = 0;
            break;
          case UniversalMessage_Domain_DOMAIN_INFOTAINMENT:
            ESP_LOGV(TAG, "[%s] VCSEC authenticated, queuing INFOTAINMENT auth", current_command.execute_name.c_str());
            current_command.state = BLECommandState::WAITING_FOR_INFOTAINMENT_AUTH;
            current_command.retry_count = 0;
            break;
          case UniversalMessage_Domain_DOMAIN_BROADCAST:
            ESP_LOGE(TAG, "[%s] Invalid state: VCSEC authenticated but no auth required", current_command.execute_name.c_str());
            // pop command
            command_queue_.pop();
            return 0;
          }
        }
        else if ((domain == UniversalMessage_Domain_DOMAIN_INFOTAINMENT) && (current_command.state == BLECommandState::WAITING_FOR_INFOTAINMENT_AUTH_RESPONSE))
        {
          ESP_LOGV(TAG, "[%s] INFOTAINMENT authenticated, ready to execute", current_command.execute_name.c_str());
          current_command.state = BLECommandState::READY;
          current_command.retry_count = 0;
        }
        command_queue_.front() = current_command;
      }
      return 0;
    }
  void TeslaBLEVehicle::invalidateSession(UniversalMessage_Domain domain)
    {
      auto session = tesla_ble_client_->getPeer(domain);
      session->setIsValid(false);
      // check if we need to update the state in the command queue
      if (!command_queue_.empty())
      {
        BLECommand current_command = command_queue_.front();
        switch (current_command.domain)
        {
        case UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY:
          if (domain == UniversalMessage_Domain_DOMAIN_VEHICLE_SECURITY)
          {
            ESP_LOGW(TAG, "[%s] VCSEC session invalid, requesting new session info..", current_command.execute_name.c_str());
            current_command.state = BLECommandState::WAITING_FOR_VCSEC_AUTH;
          }
          command_queue_.front() = current_command;
          break;
        case UniversalMessage_Domain_DOMAIN_INFOTAINMENT:
          if (domain == UniversalMessage_Domain_DOMAIN_INFOTAINMENT)
          {
            ESP_LOGW(TAG, "[%s] INFOTAINMENT session invalid, requesting new session info..", current_command.execute_name.c_str());
            current_command.state = BLECommandState::WAITING_FOR_INFOTAINMENT_AUTH;
            number_updates_since_connection_ = 0; // Infotainment will be reset so enable a read of all the sensors
          }
          command_queue_.front() = current_command;
          break;
        default:
          break;
        }
      }
    }
  int TeslaBLEVehicle::handleInfoCarServerResponse (const CarServer_Response& carserver_response)
    {
      const auto publish_which_sensor = [this](bool present, auto entity,
                                     auto value_func, const char *description)
      {
        if constexpr (std::is_pointer_v<decltype(entity)>)
        {
          // Direct ESPHome entity pointer (switch or select)
          if (present && (entity != nullptr))
            entity->publish_state(value_func());
          else
            ESP_LOGI(TAG, "No data to set %s", description);
        }
        else
        {
          // Existing sensor ID handling
          if (present)
            this->publishSensor(entity, value_func());
          else
            ESP_LOGI(TAG, "No data to set %s", description);
        }
      };
      switch (carserver_response.which_response_msg)
      {
        case CarServer_Response_vehicleData_tag:
          time_t timestamp;
          time (&timestamp);
          if (carserver_response.response_msg.vehicleData.has_charge_state)
          {
            const auto &charge_state = carserver_response.response_msg.vehicleData.charge_state;
            /*
            *   There are two battery level fields, optional_usable_battery_level and optional_battery_level.
            *   The former seems to correspond to that provided by the Tesla app and in the car and so is used here.
            */
            publish_which_sensor (charge_state.which_optional_usable_battery_level, NumericSensorId::ChargeState,
                                  [&]() {return charge_state.optional_usable_battery_level.usable_battery_level;}, "car battery level");
            publish_which_sensor (charge_state.which_optional_charger_actual_current, NumericSensorId::ChargeCurrent,
                                  [&]() {return charge_state.optional_charger_actual_current.charger_actual_current;}, "actual current");
            publish_which_sensor (charge_state.which_optional_charger_voltage, NumericSensorId::ChargeVoltage,
                                  [&]() {return charge_state.optional_charger_voltage.charger_voltage;}, "charger voltage");
            publish_which_sensor (charge_state.which_optional_charger_power, NumericSensorId::ChargePower,
                                  [&]() {return charge_state.optional_charger_power.charger_power;}, "charger power");
            publish_which_sensor (charge_state.which_optional_charge_limit_soc, NumericSensorId::MaxSoc,
                                  [&]() {return charge_state.optional_charge_limit_soc.charge_limit_soc;}, "soc limit");
            publish_which_sensor (charge_state.which_optional_charging_amps, NumericSensorId::MaxAmps,
                                  [&]() {return charge_state.optional_charging_amps.charging_amps;}, "charging amps");
            publish_which_sensor (charge_state.which_optional_charge_current_request_max, NumericSensorId::ChargeCurrentRequestMax,
                                  [&]() {return charge_state.optional_charge_current_request_max.charge_current_request_max;}, "charge current request max");
            publish_which_sensor (charge_state.which_optional_minutes_to_charge_limit, NumericSensorId::MinsToLimit,
                                  [&]() {return charge_state.optional_minutes_to_charge_limit.minutes_to_charge_limit;}, "minutes to charge limit");
            publish_which_sensor (charge_state.which_optional_battery_range, NumericSensorId::BatteryRange,
                                  [&]() {return charge_state.optional_battery_range.battery_range;}, "battery range");
            publish_which_sensor (charge_state.which_optional_charge_energy_added, NumericSensorId::ChargeEnergyAdded,
                                  [&]() {return charge_state.optional_charge_energy_added.charge_energy_added;}, "energy added");
            publish_which_sensor (charge_state.which_optional_charge_miles_added_ideal, NumericSensorId::ChargeDistanceAdded,
                                  [&]() {return charge_state.optional_charge_miles_added_ideal.charge_miles_added_ideal;}, "miles added");
            publish_which_sensor (charge_state.which_optional_charger_phases, NumericSensorId::ChargerPhases,
                                  [&]() {return charge_state.optional_charger_phases.charger_phases;}, "charger phases");
            publish_which_sensor (charge_state.which_optional_charge_rate_mph, NumericSensorId::ChargeRate,
                                  [&]() {return charge_state.optional_charge_rate_mph.charge_rate_mph;}, "charge rate");
            if (charge_state.has_charging_state)
            {
              charging_state_raw_ = charge_state.charging_state.which_type;
              switch (charging_state_raw_)
              {
                case CarServer_ChargeState_ChargingState_Starting_tag:
                case CarServer_ChargeState_ChargingState_Charging_tag:
                  if (car_is_charging_ == NotCharging) {car_is_charging_ = ChargingJustStarted;} // Set to 1 when charging starts to trigger immediate poll
                  break;
                case CarServer_ChargeState_ChargingState_Unknown_tag:
                case CarServer_ChargeState_ChargingState_Disconnected_tag:
                case CarServer_ChargeState_ChargingState_NoPower_tag:
                case CarServer_ChargeState_ChargingState_Stopped_tag:
                  publishSensor (NumericSensorId::MinsToLimit, NAN); // If not charging, minutes to limit makes no sense
                  [[fallthrough]];
                default:
                  car_is_charging_ = NotCharging;
              }
              if (charger_switch_ != nullptr)
              {
                charger_switch_->publish_state ((charging_state_raw_ == CarServer_ChargeState_ChargingState_Charging_tag) ||
                                                (charging_state_raw_ == CarServer_ChargeState_ChargingState_Starting_tag) ||
                                                (charging_state_raw_ == CarServer_ChargeState_ChargingState_Calibrating_tag));
              }
            }
            // Beware that the lookups are undefined if there's no data but publish_which_sensor (currently!!) doesn't do the lookup if they're undefined
            publish_which_sensor (charge_state.has_charging_state, TextSensorId::ChargingState,
                                  [&]() {return lookup_charging_state(charging_state_raw_);}, "charging state");
            publish_which_sensor (charge_state.has_charge_port_latch, TextSensorId::ChargePortLatchState,
                                  [&]() {return lookup_charge_port_latch_state (charge_state.charge_port_latch.which_type);}, "charge port latch");
            publish_which_sensor (charge_state.which_optional_charge_limit_reason, TextSensorId::ChargeLimitReason,
                                  [&]() {return lookup_charge_limit_reason (charge_state.optional_charge_limit_reason.charge_limit_reason);}, "charge limit reason");
            publish_which_sensor (charge_state.which_optional_charge_port_door_open, BinarySensorId::IsChargeFlapOpen,
                                  [&]() {return charge_state.optional_charge_port_door_open.charge_port_door_open;}, "charge flap");
            publishSensor (TextSensorId::LastUpdate, ctime(&timestamp));
          }
          else if (carserver_response.response_msg.vehicleData.has_drive_state)
          {
            const auto &drive_state = carserver_response.response_msg.vehicleData.drive_state;
            publish_which_sensor (drive_state.has_shift_state, TextSensorId::ShiftState,
                                  [&]() {return lookup_shift_state (drive_state.shift_state.which_type);}, "shift state");
            publish_which_sensor (drive_state.which_optional_odometer_in_hundredths_of_a_mile, NumericSensorId::Odometer,
                                  [&]() {return drive_state.optional_odometer_in_hundredths_of_a_mile.odometer_in_hundredths_of_a_mile;}, "odometer");
            publishSensor (TextSensorId::LastUpdate, ctime(&timestamp));
          }
          else if (carserver_response.response_msg.vehicleData.has_climate_state)
          {
            const auto &climate_state = carserver_response.response_msg.vehicleData.climate_state;
            publish_which_sensor (climate_state.which_optional_is_climate_on, BinarySensorId::IsClimateOn,
                                  [&]() {return climate_state.optional_is_climate_on.is_climate_on;}, "climate on/off");
            publish_which_sensor (climate_state.which_optional_inside_temp_celsius, NumericSensorId::InternalTemp,
                                  [&]() {return climate_state.optional_inside_temp_celsius.inside_temp_celsius;}, "inside temperature");
            publish_which_sensor (climate_state.which_optional_outside_temp_celsius, NumericSensorId::ExternalTemp,
                                  [&]() {return climate_state.optional_outside_temp_celsius.outside_temp_celsius;}, "outside temperature");
            publish_which_sensor (climate_state.which_optional_driver_temp_setting, NumericSensorId::DriverTemp,
                                  [&]() {return climate_state.optional_driver_temp_setting.driver_temp_setting;}, "driver temperature");
            publish_which_sensor (climate_state.has_defrost_mode, TextSensorId::DefrostState,
                                  [&]() {return lookup_defrost_state (climate_state.defrost_mode.which_type);}, "defrost mode");
            if (climate_state.has_defrost_mode && (defrost_switch_ != nullptr))
            {
              defrost_switch_->publish_state (climate_state.defrost_mode.which_type != CarServer_ClimateState_DefrostMode_Off_tag);
            }
            publish_which_sensor (climate_state.which_optional_cabin_overheat_protection, cabin_overheat_select_,
                                  [&]() {
                                          switch (climate_state.optional_cabin_overheat_protection.cabin_overheat_protection)
                                          {
                                            case CarServer_ClimateState_CabinOverheatProtection_E_CabinOverheatProtectionOff:     return std::string ("Off");
                                            case CarServer_ClimateState_CabinOverheatProtection_E_CabinOverheatProtectionOn:      return std::string ("On");
                                            case CarServer_ClimateState_CabinOverheatProtection_E_CabinOverheatProtectionFanOnly: return std::string ("Fan");
                                            default: return std::string ("Unknown");
                                          }
                                        }, "cabin overheat status");
            publish_which_sensor (climate_state.which_optional_cop_activation_temperature, cabin_overheat_temp_select_,
                                  [&]() {
                                          switch (climate_state.optional_cop_activation_temperature.cop_activation_temperature)
                                          {
                                            case CarServer_ClimateState_CopActivationTemp_CopActivationTempLow:    return std::string ("Low");
                                            case CarServer_ClimateState_CopActivationTemp_CopActivationTempMedium: return std::string ("Medium");
                                            case CarServer_ClimateState_CopActivationTemp_CopActivationTempHigh:   return std::string ("High");
                                            default: return std::string ("Unknown");
                                          }
                                        }, "cabin overheat temperature");
            // Front left: Auto takes precedence over the numeric heater level.
            if (climate_state.which_optional_auto_seat_climate_left && climate_state.optional_auto_seat_climate_left.auto_seat_climate_left)
              publish_if (seat_heater_front_left_select_, "Auto");
            else
              publish_which_sensor (climate_state.which_optional_seat_heater_left, seat_heater_front_left_select_,
                                    [&]() {return lookup_seat_heater_level (climate_state.optional_seat_heater_left.seat_heater_left);}, "front left seat heater");
            // Front right: Auto takes precedence over the numeric heater level.
            if (climate_state.which_optional_auto_seat_climate_right && climate_state.optional_auto_seat_climate_right.auto_seat_climate_right)
              publish_if (seat_heater_front_right_select_, "Auto");
            else
              publish_which_sensor (climate_state.which_optional_seat_heater_right, seat_heater_front_right_select_,
                                    [&]() {return lookup_seat_heater_level (climate_state.optional_seat_heater_right.seat_heater_right);}, "front right seat heater");
            // Rear left
            publish_which_sensor (climate_state.which_optional_seat_heater_rear_left, seat_heater_rear_left_select_,
                                  [&]() {return lookup_seat_heater_level (climate_state.optional_seat_heater_rear_left.seat_heater_rear_left);}, "rear left seat heater");
            // Rear centre
            publish_which_sensor (climate_state.which_optional_seat_heater_rear_center, seat_heater_rear_center_select_,
                                  [&]() {return lookup_seat_heater_level (climate_state.optional_seat_heater_rear_center.seat_heater_rear_center);}, "rear centre seat heater");
            // Rear right
            publish_which_sensor (climate_state.which_optional_seat_heater_rear_right, seat_heater_rear_right_select_,
                                  [&]() {return lookup_seat_heater_level (climate_state.optional_seat_heater_rear_right.seat_heater_rear_right);}, "rear right seat heater");
            if (climate_ != nullptr)
              climate_->update_from_climate_state(climate_state);
#ifdef BUILD_SCHEDULES
            // Absent means off: otherwise a sensor would stay on after the car stops reporting the flag
            // *** CHECK THIS IS VALID AND CAR DOESN'T ALWAYS INCLUDE STATE IN CLIMATE RESPONSES ***
            publishSensor (BinarySensorId::IsBatteryHeaterOn,
                           climate_state.which_optional_battery_heater ? climate_state.optional_battery_heater.battery_heater : false);
            publishSensor (BinarySensorId::IsPreconditioning,
                           climate_state.which_optional_is_preconditioning ? climate_state.optional_is_preconditioning.is_preconditioning : false);
#endif // BUILD_SCHEDULES
            publishSensor (TextSensorId::LastUpdate, ctime(&timestamp));
          }
          else if (carserver_response.response_msg.vehicleData.has_closures_state)
          {
            const auto &closures_state = carserver_response.response_msg.vehicleData.closures_state;
            publish_which_sensor (closures_state.which_optional_door_open_trunk_rear, BinarySensorId::IsBootOpen,
                                  [&]() {return closures_state.optional_door_open_trunk_rear.door_open_trunk_rear;}, "boot state");
            publish_which_sensor (closures_state.which_optional_door_open_trunk_front, BinarySensorId::IsFrunkOpen,
                                  [&]() {return closures_state.optional_door_open_trunk_front.door_open_trunk_front;}, "frunk state");
            publish_which_sensor ((closures_state.which_optional_window_open_driver_front && closures_state.which_optional_window_open_driver_rear &&
                                   closures_state.which_optional_window_open_passenger_rear && closures_state.which_optional_window_open_passenger_front),
                                  BinarySensorId::WindowsState,
                                  [&]() {return (closures_state.optional_window_open_driver_front.window_open_driver_front ||
                                         closures_state.optional_window_open_passenger_front.window_open_passenger_front ||
                                         closures_state.optional_window_open_driver_rear.window_open_driver_rear ||
                                         closures_state.optional_window_open_passenger_rear.window_open_passenger_rear);}, "windows state");
            publish_which_sensor (closures_state.which_optional_window_open_driver_front, BinarySensorId::FrontDriverWindow,
                                  [&]() {return closures_state.optional_window_open_driver_front.window_open_driver_front;}, "front driver window");
            publish_which_sensor (closures_state.which_optional_window_open_passenger_front, BinarySensorId::FrontPassengerWindow,
                                  [&]() {return closures_state.optional_window_open_passenger_front.window_open_passenger_front;}, "front passenger window");
            publish_which_sensor (closures_state.which_optional_window_open_driver_rear, BinarySensorId::RearDriverWindow,
                                  [&]() {return closures_state.optional_window_open_driver_rear.window_open_driver_rear;}, "rear driver window");
            publish_which_sensor (closures_state.which_optional_window_open_passenger_rear, BinarySensorId::RearPassengerWindow,
                                  [&]() {return closures_state.optional_window_open_passenger_rear.window_open_passenger_rear;}, "rear passenger window");
            publishSensor (TextSensorId::LastUpdate, ctime(&timestamp));
          }
          else if (carserver_response.response_msg.vehicleData.has_tire_pressure_state)
          {
            const auto &tire_pressure_state = carserver_response.response_msg.vehicleData.tire_pressure_state;
            publish_which_sensor (tire_pressure_state.which_optional_tpms_pressure_fl, NumericSensorId::TpmsFl,
                                  [&]() {return tire_pressure_state.optional_tpms_pressure_fl.tpms_pressure_fl;}, "front left tyre pressure");
            publish_which_sensor (tire_pressure_state.which_optional_tpms_pressure_fr, NumericSensorId::TpmsFr,
                                  [&]() {return tire_pressure_state.optional_tpms_pressure_fr.tpms_pressure_fr;}, "front right tyre pressure");
            publish_which_sensor (tire_pressure_state.which_optional_tpms_pressure_rl, NumericSensorId::TpmsRl,
                                  [&]() {return tire_pressure_state.optional_tpms_pressure_rl.tpms_pressure_rl;}, "rear left tyre pressure");
            publish_which_sensor (tire_pressure_state.which_optional_tpms_pressure_rr, NumericSensorId::TpmsRr,
                                  [&]() {return tire_pressure_state.optional_tpms_pressure_rr.tpms_pressure_rr;}, "rear right tyre pressure");

            // The car's own low pressure warnings (soft or hard), as a list of the affected wheels
            const bool has_tyre_warnings =
                tire_pressure_state.which_optional_tpms_hard_warning_fl || tire_pressure_state.which_optional_tpms_soft_warning_fl ||
                tire_pressure_state.which_optional_tpms_hard_warning_fr || tire_pressure_state.which_optional_tpms_soft_warning_fr ||
                tire_pressure_state.which_optional_tpms_hard_warning_rl || tire_pressure_state.which_optional_tpms_soft_warning_rl ||
                tire_pressure_state.which_optional_tpms_hard_warning_rr || tire_pressure_state.which_optional_tpms_soft_warning_rr;
            publish_which_sensor (has_tyre_warnings, TextSensorId::TyrePressureWarning,
                                  [&]() {
                                    std::string wheels;
                                    const auto add = [&wheels](bool warning, const char *wheel) {
                                      if (!warning) return;
                                      if (!wheels.empty()) wheels += ", ";
                                      wheels += wheel;
                                    };
                                    // A warning that is not present in the message is false
                                    add ((tire_pressure_state.which_optional_tpms_hard_warning_fl && tire_pressure_state.optional_tpms_hard_warning_fl.tpms_hard_warning_fl) ||
                                         (tire_pressure_state.which_optional_tpms_soft_warning_fl && tire_pressure_state.optional_tpms_soft_warning_fl.tpms_soft_warning_fl), "Front left");
                                    add ((tire_pressure_state.which_optional_tpms_hard_warning_fr && tire_pressure_state.optional_tpms_hard_warning_fr.tpms_hard_warning_fr) ||
                                         (tire_pressure_state.which_optional_tpms_soft_warning_fr && tire_pressure_state.optional_tpms_soft_warning_fr.tpms_soft_warning_fr), "Front right");
                                    add ((tire_pressure_state.which_optional_tpms_hard_warning_rl && tire_pressure_state.optional_tpms_hard_warning_rl.tpms_hard_warning_rl) ||
                                         (tire_pressure_state.which_optional_tpms_soft_warning_rl && tire_pressure_state.optional_tpms_soft_warning_rl.tpms_soft_warning_rl), "Rear left");
                                    add ((tire_pressure_state.which_optional_tpms_hard_warning_rr && tire_pressure_state.optional_tpms_hard_warning_rr.tpms_hard_warning_rr) ||
                                         (tire_pressure_state.which_optional_tpms_soft_warning_rr && tire_pressure_state.optional_tpms_soft_warning_rr.tpms_soft_warning_rr), "Rear right");
                                    return wheels.empty() ? std::string("None") : wheels;
                                  }, "tyre pressure warning");
            publishSensor (TextSensorId::LastUpdate, ctime(&timestamp));
          }
          else if (carserver_response.response_msg.vehicleData.has_software_update_state)
          {
            const auto &software_update = carserver_response.response_msg.vehicleData.software_update_state;
            const char *status = "Unknown";
            bool update_available = false;
            if (software_update.has_status)
            {
              switch (software_update.status.which_type)
              {
                case CarServer_SoftwareUpdateState_SoftwareUpdateStatus_Installing_tag:
                  status = "Installing";
                  update_available = true;
                  break;
                case CarServer_SoftwareUpdateState_SoftwareUpdateStatus_Scheduled_tag:
                  status = "Scheduled";
                  update_available = true;
                  break;
                case CarServer_SoftwareUpdateState_SoftwareUpdateStatus_Available_tag:
                  status = "Available";
                  update_available = true;
                  break;
                case CarServer_SoftwareUpdateState_SoftwareUpdateStatus_DownloadingWifiWait_tag:
                  status = "Downloading Wi-Fi wait";
                  update_available = true;
                  break;
                case CarServer_SoftwareUpdateState_SoftwareUpdateStatus_Downloading_tag:
                  status = "Downloading";
                  update_available = true;
                  break;
                case CarServer_SoftwareUpdateState_SoftwareUpdateStatus_Unknown_tag:
                  status = "No update available";
                  break;
                default:
                  break;
              }
            }
            publishSensor (BinarySensorId::SoftwareUpdateAvailable, update_available);
            publishSensor (TextSensorId::SoftwareUpdateState, status);
            if (software_update.which_optional_version)
              publishSensor (TextSensorId::SoftwareUpdateVersion, software_update.optional_version.version);
            else
              publishSensor (TextSensorId::SoftwareUpdateVersion, "Unknown");
            publishSensor (NumericSensorId::SoftwareUpdateDownloadProgress, ((update_available && software_update.which_optional_download_perc) ? software_update.optional_download_perc.download_perc : NAN));
            publishSensor (NumericSensorId::SoftwareUpdateInstallProgress, ((update_available && software_update.which_optional_install_perc) ? software_update.optional_install_perc.install_perc : NAN));
            publishSensor (TextSensorId::LastUpdate, ctime(&timestamp));
          }
#ifdef BUILD_SCHEDULES
          else if (carserver_response.response_msg.vehicleData.has_charge_schedule_state)
          {
            auto& charge_schedule_state_ = carserver_response.response_msg.vehicleData.charge_schedule_state;
            schedules_json_.clear();
            schedules_json_ = "{\"charge_schedules\": [";
            char hhmm_[16]; //16 is too large but it avoids compiler warnings!
            for (size_t i = 0; i < charge_schedule_state_.charge_schedules_count; i++)
            {
              const auto &s = charge_schedule_state_.charge_schedules[i];
              if (i != 0)
                  schedules_json_ += ",";
              schedules_json_ += "{\"id\":";
              schedules_json_ += std::to_string(s.id);
              schedules_json_ += ",\"name\":";
              schedules_json_ = schedules_json_ + "\"" + json_escape(s.name) + "\"";
              schedules_json_ += ",\"days\":";
              schedules_json_ += std::to_string(s.days_of_week);
              schedules_json_ = schedules_json_ + ",\"*days\":\"" + days_to_string(s.days_of_week) + "\"";
              schedules_json_ += ",\"start_enabled\":";
              schedules_json_ += s.start_enabled ? "true" : "false";
              schedules_json_ += ",\"start_time\":";
              schedules_json_ += std::to_string(s.start_time);
              schedules_json_ += ",\"*start_time\":";
              snprintf (hhmm_, sizeof (hhmm_), "\"%02d:%02d\"", static_cast<int>(s.start_time / 60), static_cast<int>(s.start_time % 60));
              schedules_json_ += hhmm_;
              schedules_json_ += ",\"end_enabled\":";
              schedules_json_ += s.end_enabled ? "true" : "false";
              schedules_json_ += ",\"end_time\":";
              schedules_json_ += std::to_string(s.end_time);
              schedules_json_ += ",\"*end_time\":";
              snprintf (hhmm_, sizeof (hhmm_), "\"%02d:%02d\"", static_cast<int>(s.end_time / 60), static_cast<int>(s.end_time % 60));
              schedules_json_ += hhmm_;
              schedules_json_ += ",\"one_time\":";
              schedules_json_ += s.one_time ? "true" : "false";
              schedules_json_ += ",\"enabled\":";
              schedules_json_ += s.enabled ? "true" : "false";
              schedules_json_ += ",\"latitude\":";
              schedules_json_ += std::to_string(s.latitude);
              schedules_json_ += ",\"longitude\":";
              schedules_json_ += std::to_string(s.longitude);
              schedules_json_ += "}";
            }
            schedules_json_ += "]}";
            fire_homeassistant_event ("esphome.tesla_schedules_updated", {
                    {"version", "0.1"},
                    {"comment", "Fields starting with * are derived"},
                    {"count", std::to_string(charge_schedule_state_.charge_schedules_count)},
                    {"schedules", schedules_json_} });
          }
          else if (carserver_response.response_msg.vehicleData.has_preconditioning_schedule_state)
          {
#ifdef CarServer_PreconditioningScheduleState_size // Only defined if the TeslaBLE library decodes the schedules (not callbacks)
            auto& precondition_schedule_state_ = carserver_response.response_msg.vehicleData.preconditioning_schedule_state;
            schedules_json_.clear();
            schedules_json_ = "{\"precondition_schedules\": [";
            char hhmm_[16];
            for (size_t i = 0; i < precondition_schedule_state_.precondition_schedules_count; i++)
            {
              const auto &s = precondition_schedule_state_.precondition_schedules[i];
              if (i != 0)
                  schedules_json_ += ",";
              schedules_json_ += "{\"id\":";
              schedules_json_ += std::to_string(s.id);
              schedules_json_ = schedules_json_ + ",\"name\":\"" + json_escape(s.name) + "\"";
              schedules_json_ += ",\"days\":";
              schedules_json_ += std::to_string(s.days_of_week);
              schedules_json_ = schedules_json_ + ",\"*days\":\"" + days_to_string(s.days_of_week) + "\"";
              schedules_json_ += ",\"precondition_time\":";
              schedules_json_ += std::to_string(s.precondition_time);
              schedules_json_ += ",\"*precondition_time\":";
              snprintf (hhmm_, sizeof (hhmm_), "\"%02d:%02d\"", static_cast<int>(s.precondition_time / 60), static_cast<int>(s.precondition_time % 60));
              schedules_json_ += hhmm_;
              schedules_json_ += ",\"one_time\":";
              schedules_json_ += s.one_time ? "true" : "false";
              schedules_json_ += ",\"enabled\":";
              schedules_json_ += s.enabled ? "true" : "false";
              schedules_json_ += ",\"latitude\":";
              schedules_json_ += std::to_string(s.latitude);
              schedules_json_ += ",\"longitude\":";
              schedules_json_ += std::to_string(s.longitude);
              schedules_json_ += "}";
            }
            schedules_json_ += "]}";
            fire_homeassistant_event ("esphome.tesla_precondition_schedules_updated", {
                    {"version", "0.1"},
                    {"comment", "Fields starting with * are derived"},
                    {"count", std::to_string(precondition_schedule_state_.precondition_schedules_count)},
                    {"schedules", schedules_json_} });
#else
            ESP_LOGW (TAG, "Precondition schedules received but the TeslaBLE library in use cannot decode them, see docs/charging_schedules.md");
#endif
          }
#endif // BUILD_SCHEDULES
          break;
        case 0: // No data in the response but presumably otherwise ok (controls) 
          break;
        default:
          ESP_LOGW (TAG, "[handleInfoCarServerResponse] Non vehicle data response %d", carserver_response.which_response_msg);
      }
      return 0;
    }
  int TeslaBLEVehicle::handleVCSECVehicleStatus (const VCSEC_VehicleStatus &vehicleStatus)
    {
      if (infotainment_state_unknown_)
      { // Infotainment sensors are Unknown but VCSEC data is arriving and car must be present so likely connection dropped and recovered.
        uint32_t now = millis();
        if ((now - last_wake_attempt_) > WAKE_COOLDOWN)
        { // Ensure we don't wake too frequently
          last_wake_attempt_ = now;
          TeslaBLEVehicle::wakeVehicle();
          ESP_LOGW (TAG, "Waking car after BLE disconnection");
        }
      }
      log_vehicle_status(TAG, &vehicleStatus);
      switch (vehicleStatus.vehicleSleepStatus)
      {
        case VCSEC_VehicleSleepStatus_E_VEHICLE_SLEEP_STATUS_AWAKE:
          publishSensor (BinarySensorId::IsAsleep, false);
          break;
        case VCSEC_VehicleSleepStatus_E_VEHICLE_SLEEP_STATUS_ASLEEP:
          publishSensor (BinarySensorId::IsAsleep, true);
          break;
        case VCSEC_VehicleSleepStatus_E_VEHICLE_SLEEP_STATUS_UNKNOWN:
        default:
          publishUnknown (BinarySensorId::IsAsleep);
          break;
      } // switch vehicleSleepStatus
      switch (vehicleStatus.userPresence)
      {
        case VCSEC_UserPresence_E_VEHICLE_USER_PRESENCE_PRESENT:
          publishSensor (BinarySensorId::IsUserPresent, true);
          break;
        case VCSEC_UserPresence_E_VEHICLE_USER_PRESENCE_NOT_PRESENT:
          publishSensor (BinarySensorId::IsUserPresent, false);
          break;
        case VCSEC_UserPresence_E_VEHICLE_USER_PRESENCE_UNKNOWN:
        default:
          publishUnknown (BinarySensorId::IsUserPresent);
          break;
      } // switch userPresence
      switch (vehicleStatus.vehicleLockState)
      {
        case VCSEC_VehicleLockState_E_VEHICLELOCKSTATE_UNLOCKED:
        case VCSEC_VehicleLockState_E_VEHICLELOCKSTATE_SELECTIVE_UNLOCKED:
          publishSensor (BinarySensorId::IsUnlocked, true);
          break;
        case VCSEC_VehicleLockState_E_VEHICLELOCKSTATE_LOCKED:
        case VCSEC_VehicleLockState_E_VEHICLELOCKSTATE_INTERNAL_LOCKED:
          publishSensor (BinarySensorId::IsUnlocked, false);
          break;
        default:
          publishUnknown (BinarySensorId::IsUnlocked);
          break;
      } // switch vehicleLockState
      if (vehicleStatus.has_closureStatuses)
      {
        switch (vehicleStatus.closureStatuses.chargePort)
        {
          case VCSEC_ClosureState_E_CLOSURESTATE_OPEN:
            publishSensor (BinarySensorId::IsChargeFlapOpen, true);
            break;
          case VCSEC_ClosureState_E_CLOSURESTATE_CLOSED:
            publishSensor (BinarySensorId::IsChargeFlapOpen, false);
            break;
          default:
            publishBinaryClosureState (BinarySensorId::IsChargeFlapOpen, vehicleStatus.closureStatuses.chargePort);
            break;
        } // switch chargePort
        /*
        *   VCSEC reports boot and frunk states with every status poll (also while asleep), so use it instead of  waiting for the
        *   much less frequent INFOTAINMENT closures poll. Thus Boot/Frunk covers update within seconds of being opened or closed.
        */
        publishBinaryClosureState (BinarySensorId::IsBootOpen, vehicleStatus.closureStatuses.rearTrunk);
        publishBinaryClosureState (BinarySensorId::IsFrunkOpen, vehicleStatus.closureStatuses.frontTrunk);
        publishSensor (TextSensorId::FrontDriverDoorClosureState,    lookup_closure_state (vehicleStatus.closureStatuses.frontDriverDoor));
        publishSensor (TextSensorId::FrontPassengerDoorClosureState, lookup_closure_state (vehicleStatus.closureStatuses.frontPassengerDoor));
        publishSensor (TextSensorId::RearDriverDoorClosureState,     lookup_closure_state (vehicleStatus.closureStatuses.rearDriverDoor));
        publishSensor (TextSensorId::RearPassengerDoorClosureState,  lookup_closure_state (vehicleStatus.closureStatuses.rearPassengerDoor));
        publishSensor (TextSensorId::FrontTrunkClosureState,         lookup_closure_state (vehicleStatus.closureStatuses.frontTrunk));
        publishSensor (TextSensorId::RearTrunkClosureState,          lookup_closure_state (vehicleStatus.closureStatuses.rearTrunk));
      }
      else
      {
        /*
        *   The car only includes closureStatuses while unlocked, and closing the boot usually locks the car, so the final CLOSED
        *   state never arrives via VCSEC. The car refuses to lock while a door, the boot or frunk is open, so a locked car means
        *   both are closed: report it straight away. While awake, confirm it (or, if still unlocked, find out) by asking for the
        *   closures state - a 'get', so it never wakes the car - at most once per CLOSURES_FOLLOWUP_POLL_PERIOD.
        */
        auto *boot = binary_sensors_[static_cast<size_t>(BinarySensorId::IsBootOpen)];
        auto *frunk = binary_sensors_[static_cast<size_t>(BinarySensorId::IsFrunkOpen)];
        bool believed_open = (((boot != nullptr)   && boot->has_state()  && boot->state) || 
                              ((frunk != nullptr)  && frunk->has_state() && frunk->state));
        bool locked = (vehicleStatus.vehicleLockState == VCSEC_VehicleLockState_E_VEHICLELOCKSTATE_LOCKED) ||
                      (vehicleStatus.vehicleLockState == VCSEC_VehicleLockState_E_VEHICLELOCKSTATE_INTERNAL_LOCKED);
        if (locked)
        { // Everything must be closed
          publishSensor (BinarySensorId::IsBootOpen,                   false);
          publishSensor (BinarySensorId::IsFrunkOpen,                  false);
          publishSensor (TextSensorId::FrontDriverDoorClosureState,    lookup_closure_state (VCSEC_ClosureState_E_CLOSURESTATE_CLOSED));
          publishSensor (TextSensorId::FrontPassengerDoorClosureState, lookup_closure_state (VCSEC_ClosureState_E_CLOSURESTATE_CLOSED));
          publishSensor (TextSensorId::RearDriverDoorClosureState,     lookup_closure_state (VCSEC_ClosureState_E_CLOSURESTATE_CLOSED));
          publishSensor (TextSensorId::RearPassengerDoorClosureState,  lookup_closure_state (VCSEC_ClosureState_E_CLOSURESTATE_CLOSED));
          publishSensor (TextSensorId::FrontTrunkClosureState,         lookup_closure_state (VCSEC_ClosureState_E_CLOSURESTATE_CLOSED));
          publishSensor (TextSensorId::RearTrunkClosureState,          lookup_closure_state (VCSEC_ClosureState_E_CLOSURESTATE_CLOSED));
        }
        uint32_t now = millis();
        if (believed_open && (vehicleStatus.vehicleSleepStatus == VCSEC_VehicleSleepStatus_E_VEHICLE_SLEEP_STATUS_AWAKE) &&
            ((now - last_closures_followup_poll_) > CLOSURES_FOLLOWUP_POLL_PERIOD))
        {
          last_closures_followup_poll_ = now;
          ESP_LOGD(TAG, "Closure state not reported by VCSEC while a closure was open (locked=%d), polling INFOTAINMENT closures state", locked);
          sendCarServerVehicleActionMessage (BLE_CarServer_VehicleAction::GET_CLOSURES_STATE, 0);
        }
      }
      return 0;
    }
  void TeslaBLEVehicle::gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                                              esp_ble_gattc_cb_param_t *param)
    {
      ESP_LOGV(TAG, "GATTC event %d", event);
      switch (event)
      {
      case ESP_GATTC_CONNECT_EVT:
      {
        break;
      }
      case ESP_GATTC_OPEN_EVT:
      {
        if (param->open.status == ESP_GATT_OK)
        {
          ESP_LOGI(TAG, "Connected successfully!");
//          this->status_clear_warning();
//          ble_disconnected_ = BleConnected;
//          number_updates_since_connection_ = 0; //Reset update loop counter
//          publishSensor (NumericSensorId::BleDisconnectedTime, 0);
          // generate random connection id 16 bytes
          pb_byte_t connection_id[16];
          for (int i = 0; i < 16; i++)
          {
            connection_id[i] = esp_random();
          }
          ESP_LOGD(TAG, "Connection ID: %s", format_hex(connection_id, 16).c_str());
          tesla_ble_client_->setConnectionID(connection_id);
        }
        break;
      }
      case ESP_GATTC_SRVC_CHG_EVT:
      {
        esp_bd_addr_t bda;
        memcpy(bda, param->srvc_chg.remote_bda, sizeof(esp_bd_addr_t));
        ESP_LOGD(TAG, "ESP_GATTC_SRVC_CHG_EVT, bd_addr: %s", format_hex(bda, sizeof(esp_bd_addr_t)).c_str());
        break;
      }
      case ESP_GATTC_CLOSE_EVT:
      {
// Consider clearing ble_read_buffer_ & the read, write & response queues so a half-received message or queued chunks from the old connection can't be used on the next connection. But the BLE library should do some anyway so shouldn't be necessary.
        ESP_LOGW(TAG, "BLE connection closed!");
        ble_disconnected_ = BleDisconnected;
        // set binary sensors to unknown
        if (ble_disconnected_min_time_ == 0)
        { // If delay time zero, then set Unknown on any disconnect however fleeting
            this->setUnknown ();
            ble_disconnected_ = BleDisconnectedUnknownsSet;
        }
        ble_disconnected_time_ = millis();
        this->status_set_warning("BLE connection closed");
        break;
      }
      case ESP_GATTC_DISCONNECT_EVT:
      {
        this->handle_ = 0;
        this->read_handle_ = 0;
        this->write_handle_ = 0;
        ESP_LOGW(TAG, "Disconnected!");
        break;
      }
      case ESP_GATTC_SEARCH_CMPL_EVT:
      {
        auto *readChar = this->parent()->get_characteristic(this->service_uuid_, this->read_uuid_);
        if (readChar == nullptr)
        {
          ESP_LOGW(TAG, "No read characteristic found at service %s read %s", SERVICE_UUID, READ_UUID);
          break;
        }
        this->read_handle_ = readChar->handle;
        auto reg_status = esp_ble_gattc_register_for_notify(this->parent()->get_gattc_if(), this->parent()->get_remote_bda(), readChar->handle);
        if (reg_status)
        {
          ESP_LOGW(TAG, "esp_ble_gattc_register_for_notify failed, status=%d", reg_status);
          break;
        }
        auto *writeChar = this->parent()->get_characteristic(this->service_uuid_, this->write_uuid_);
        if (writeChar == nullptr)
        {
          ESP_LOGW(TAG, "No write characteristic found at service %s write %s", SERVICE_UUID, WRITE_UUID);
          break;
        }
        this->write_handle_ = writeChar->handle;
        ESP_LOGD(TAG, "Successfully set read and write char handle");
        break;
      }
      case ESP_GATTC_UNREG_EVT:
      {
        ESP_LOGD(TAG, "ESP_GATTC_UNREG_EVT ");
        break;
      }
      case ESP_GATTC_READ_CHAR_EVT:
      {
        if (param->read.conn_id != this->parent()->get_conn_id())
          break;
        if (param->read.status != ESP_GATT_OK)
        {
          ESP_LOGW(TAG, "Error reading char at handle %d, status=%d", param->read.handle, param->read.status);
          break;
        }
        ESP_LOGD(TAG, "ESP_GATTC_READ_CHAR_EVT ");
        break;
      }
      case ESP_GATTC_REG_FOR_NOTIFY_EVT:
      {
        if (param->reg_for_notify.status != ESP_GATT_OK)
        {
          ESP_LOGE(TAG, "reg for notify failed, error status = %x", param->reg_for_notify.status);
          break;
        }
        this->parent_->set_state (espbt::ClientState::ESTABLISHED);
        this->status_clear_warning();
        ble_disconnected_ = BleConnected;
        number_updates_since_connection_ = 0; //Reset update loop counter
        publishSensor (NumericSensorId::BleDisconnectedTime, 0);
        if (!key_ready_)
          ESP_LOGE (TAG, "Connected, but no usable private key (use regenerate_key)");
        break;
/*        unsigned char private_key_buffer[PRIVATE_KEY_SIZE];
        size_t private_key_length = 0;
        int return_code = tesla_ble_client_->getPrivateKey(private_key_buffer, sizeof(private_key_buffer), &private_key_length);
        if (return_code != 0)
        {
          ESP_LOGE(TAG, "Failed to get private key");
          break;
        }
        ESP_LOGD(TAG, "Loaded private key");
        unsigned char public_key_buffer[PUBLIC_KEY_SIZE];
        size_t public_key_length = tesla_ble_client_->getPublicKey (public_key_buffer, sizeof (public_key_buffer));
        if (public_key_length == 0)
        {
          ESP_LOGE(TAG, "Failed to get public key - buffer too small");
          break;
        }
        ESP_LOGD(TAG, "Loaded public key");
        break;
*/      }
      case ESP_GATTC_WRITE_DESCR_EVT:
      {
        if (param->write.conn_id != this->parent()->get_conn_id())
          break;
        if (param->write.status != ESP_GATT_OK)
        {
          ESP_LOGW(TAG, "Error writing descriptor at handle %d, status=%d", param->write.handle, param->write.status);
          break;
        }
        break;
      }
      case ESP_GATTC_WRITE_CHAR_EVT:
        if (param->write.status != ESP_GATT_OK)
        {
          ESP_LOGE(TAG, "write char failed, error status = %x", param->write.status);
          break;
        }
        ESP_LOGV(TAG, "Write char success");
        break;
      case ESP_GATTC_NOTIFY_EVT:
      {
        if (param->notify.conn_id != this->parent()->get_conn_id())
        {
          ESP_LOGW(TAG, "Received notify from unknown connection");
          break;
        }
        ESP_LOGV(TAG, "RAM left: %ld, minimum was: %ld", esp_get_free_heap_size(), esp_get_minimum_free_heap_size());
        // copy notify value to buffer
        ble_read_queue_.emplace(param->notify.value, param->notify.value + param->notify.value_len);
        break;
      }
      case ESP_GATTC_CFG_MTU_EVT:
        ESP_LOGI (TAG, "ATT MTU negotiated: %d (status %d)", param->cfg_mtu.mtu, param->cfg_mtu.status);
        break;
      default:
        ESP_LOGD(TAG, "Unhandled GATTC event %d", event);
        break;
      }
    }
} // namespace esphome::tesla_ble_vehicle
