#pragma once

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <vector>
#include <queue>
#include <array>
#include <unordered_map>
#include <functional>

#include <esp_gattc_api.h>
#include <esphome/components/binary_sensor/binary_sensor.h>
#include <esphome/components/text_sensor/text_sensor.h>
#include <esphome/components/sensor/sensor.h>
#include <esphome/components/switch/switch.h>
#include <esphome/components/ble_client/ble_client.h>
#include <esphome/components/esp32_ble_tracker/esp32_ble_tracker.h>
#include <esphome/core/component.h>
#include <esphome/core/log.h>
#include <esphome/components/api/custom_api_device.h>

#include <car_server.pb.h>
#include <universal_message.pb.h>
#include <vcsec.pb.h>
#include <errors.h>

//#include "custom_binary_sensor.h"

namespace TeslaBLE
{
    class Client;
}

namespace esphome
{
    namespace tesla_ble_vehicle
    {
        namespace espbt = esphome::esp32_ble_tracker;

        enum class BLE_CarServer_VehicleAction
        {
            DO_NOTHING, // Blank empty entry
            GET_CHARGE_STATE,
            GET_CLIMATE_STATE,
            GET_DRIVE_STATE,
            GET_LOCATION_STATE,
            GET_CLOSURES_STATE,
            GET_TYRES_STATE,
            SET_CHARGING_SWITCH,
            SET_CHARGING_AMPS,
            SET_CHARGING_LIMIT,
            SET_SENTRY_SWITCH,
            SET_HVAC_SWITCH,
            SET_HVAC_STEERING_HEATER_SWITCH,
            SET_OPEN_CHARGE_PORT_DOOR,
            SET_CLOSE_CHARGE_PORT_DOOR,
            SOUND_HORN,
            FLASH_LIGHT,
            SET_WINDOWS_SWITCH,
            DEFROST_CAR,
            SET_CLIMATE_TEMP,
            MEDIA_PLAY,
            MEDIA_NEXT_TRACK,
            MEDIA_PREVIOUS_TRACK,
            SET_LOW_POWER_MODE_SWITCH,
            SET_KEEP_ACCESSORY_SWITCH,
#ifdef BUILD_SCHEDULES
            GET_CHARGE_SCHEDULE_STATE,
            DEL_CHARGING_SCHEDULE,
#endif // BUILD_SCHEDULES
            SET_CABIN_OVERHEAT_PROTECTION,
            SET_CABIN_OVERHEAT_LIMIT,
#ifdef BUILD_SCHEDULES
            ADD_CHARGE_SCHEDULE,
            GET_PRECONDITION_SCHEDULE_STATE,
            ADD_PRECONDITION_SCHEDULE,
            DEL_PRECONDITION_SCHEDULE,
            SET_SCHEDULED_DEPARTURE,
            SET_SCHEDULED_CHARGING,
#endif // BUILD_SCHEDULES
            SET_SEAT_HEATER,
            SET_AUTO_SEAT_CLIMATE,
            GET_SOFTWARE_UPDATE_STATE,
            SET_CLIMATE_KEEPER,
            INSTALL_SOFTWARE_UPDATE,
            CANCEL_SOFTWARE_UPDATE,
            _COUNT  // sentinel value to get count of entries
        };
        enum class AllowedMsg // The type of messages to send
        {
            VehicleActionMessage,
            GetVehicleDataMessage,
            Empty
        };

        enum class GetOnSet
        /*
        *   The type of get to do immediately following a set (having this means a new set doesn't need a code change if it uses an existing
        *   getxxxstate call.
        */
        {
            GetChargeState,
            GetClimateState,
            GetDriveState,
            GetLocationState,
            GetClosureState,
            GetSoftwareUpdateState,
#ifdef BUILD_SCHEDULES
            GetChargeScheduleState,
            GetPreconditionScheduleState,
#endif // BUILD_SCHEDULES
            Invalid // Eg a data read, sensor not yet implemented, etc
        };

        struct ActionMessageDetail
        /*
        *   This defines the contents of the rows of the ACTION_SPECIFICS table below. For every localActionDef, this describes the specific
        *   contents for the message to send to the car. The rows of the table must be in the same order as BLE_CarServer_VehicleAction.
        *   If a new message is needed, simply add a row to the table with the appropriate contents, no need to edit the code in the .cpp.
        */
        {
            BLE_CarServer_VehicleAction localActionDef;
            const char* action_str;
            AllowedMsg whichMsg;
            int actionTag;
            GetOnSet getOnSet;
            int numberUpdatesBetweenGets; // Only used for GetVehicleDataMessage
        };
        static constexpr std::array<ActionMessageDetail, static_cast<size_t>(BLE_CarServer_VehicleAction::_COUNT)> ACTION_SPECIFICS        {{
            {BLE_CarServer_VehicleAction::DO_NOTHING,                       "",                          AllowedMsg::Empty,                 0,                                                              GetOnSet::Invalid,                0},
            {BLE_CarServer_VehicleAction::GET_CHARGE_STATE,                 "getChargeState",            AllowedMsg::GetVehicleDataMessage, CarServer_GetVehicleData_getChargeState_tag,                    GetOnSet::Invalid,                1},
            {BLE_CarServer_VehicleAction::GET_CLIMATE_STATE,                "getClimateState",           AllowedMsg::GetVehicleDataMessage, CarServer_GetVehicleData_getClimateState_tag,                   GetOnSet::Invalid,                5},
            {BLE_CarServer_VehicleAction::GET_DRIVE_STATE,                  "getDriveState",             AllowedMsg::GetVehicleDataMessage, CarServer_GetVehicleData_getDriveState_tag,                     GetOnSet::Invalid,                1},
            {BLE_CarServer_VehicleAction::GET_LOCATION_STATE,               "getLocationState",          AllowedMsg::GetVehicleDataMessage, CarServer_GetVehicleData_getLocationState_tag,                  GetOnSet::Invalid,               10},
            {BLE_CarServer_VehicleAction::GET_CLOSURES_STATE,               "getClosuresState",          AllowedMsg::GetVehicleDataMessage, CarServer_GetVehicleData_getClosuresState_tag,                  GetOnSet::Invalid,                6},
            {BLE_CarServer_VehicleAction::GET_TYRES_STATE,                  "getTyresState",             AllowedMsg::GetVehicleDataMessage, CarServer_GetVehicleData_getTirePressureState_tag,              GetOnSet::Invalid,               17},
            {BLE_CarServer_VehicleAction::SET_CHARGING_SWITCH,              "setChargingSwitch",         AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_chargingStartStopAction_tag,            GetOnSet::GetChargeState,         0},
            {BLE_CarServer_VehicleAction::SET_CHARGING_AMPS,                "setChargingAmps",           AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_setChargingAmpsAction_tag,              GetOnSet::GetChargeState,         0},
            {BLE_CarServer_VehicleAction::SET_CHARGING_LIMIT,               "setChargingLimit",          AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_chargingSetLimitAction_tag,             GetOnSet::GetChargeState,         0},
            {BLE_CarServer_VehicleAction::SET_SENTRY_SWITCH,                "setSentrySwitch",           AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_vehicleControlSetSentryModeAction_tag,  GetOnSet::Invalid,                0},
            {BLE_CarServer_VehicleAction::SET_HVAC_SWITCH,                  "setHVACSwitch",             AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_hvacAutoAction_tag,                     GetOnSet::GetClimateState,        0},
            {BLE_CarServer_VehicleAction::SET_HVAC_STEERING_HEATER_SWITCH,  "setHVACSteeringHeatSwitch", AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_hvacSteeringWheelHeaterAction_tag,      GetOnSet::Invalid,                0},
            {BLE_CarServer_VehicleAction::SET_OPEN_CHARGE_PORT_DOOR,        "setOpenChargePortDoor",     AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_chargePortDoorOpen_tag,                 GetOnSet::Invalid,                0},
            {BLE_CarServer_VehicleAction::SET_CLOSE_CHARGE_PORT_DOOR,       "setCloseChargePortDoor",    AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_chargePortDoorClose_tag,                GetOnSet::Invalid,                0},
            {BLE_CarServer_VehicleAction::SOUND_HORN,                       "soundHorn",                 AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_vehicleControlHonkHornAction_tag,       GetOnSet::Invalid,                0},
            {BLE_CarServer_VehicleAction::FLASH_LIGHT,                      "flashLight",                AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_vehicleControlFlashLightsAction_tag,    GetOnSet::Invalid,                0},
            {BLE_CarServer_VehicleAction::SET_WINDOWS_SWITCH,               "setWindowsSwitch",          AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_vehicleControlWindowAction_tag,         GetOnSet::GetClosureState,        0},
            {BLE_CarServer_VehicleAction::DEFROST_CAR,                      "defrostCar",                AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_hvacSetPreconditioningMaxAction_tag,    GetOnSet::GetClimateState,        0},
            {BLE_CarServer_VehicleAction::SET_CLIMATE_TEMP,                 "setClimateTemp",            AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_hvacTemperatureAdjustmentAction_tag,    GetOnSet::GetClimateState,        0},
            {BLE_CarServer_VehicleAction::MEDIA_PLAY,                       "mediaPlay",                 AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_mediaPlayAction_tag,                    GetOnSet::Invalid,                0},
            {BLE_CarServer_VehicleAction::MEDIA_NEXT_TRACK,                 "mediaNextTrack",            AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_mediaNextTrack_tag,                     GetOnSet::Invalid,                0},
            {BLE_CarServer_VehicleAction::MEDIA_PREVIOUS_TRACK,             "mediaPreviousTrack",        AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_mediaPreviousTrack_tag,                 GetOnSet::Invalid,                0},
            {BLE_CarServer_VehicleAction::SET_LOW_POWER_MODE_SWITCH,        "setLowPowerModeSwitch",     AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_setLowPowerModeAction_tag,              GetOnSet::Invalid,                0},
            {BLE_CarServer_VehicleAction::SET_KEEP_ACCESSORY_SWITCH,        "setKeepAccessorySwitch",    AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_setKeepAccessoryPowerModeAction_tag,  	GetOnSet::Invalid,                0},
#ifdef BUILD_SCHEDULES
            {BLE_CarServer_VehicleAction::GET_CHARGE_SCHEDULE_STATE,        "getChargeScheduleState",    AllowedMsg::GetVehicleDataMessage, CarServer_GetVehicleData_getChargeScheduleState_tag,          	GetOnSet::Invalid,                0},
            {BLE_CarServer_VehicleAction::DEL_CHARGING_SCHEDULE,            "delChargingSchedule",       AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_removeChargeScheduleAction_tag,         GetOnSet::GetChargeScheduleState, 0},
#endif // BUILD_SCHEDULES
            {BLE_CarServer_VehicleAction::SET_CABIN_OVERHEAT_PROTECTION,    "setCabinOverheatProtection",AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_setCabinOverheatProtectionAction_tag,   GetOnSet::GetClimateState,        0},
            {BLE_CarServer_VehicleAction::SET_CABIN_OVERHEAT_LIMIT,         "setCabinOverheatLimit",     AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_setCopTempAction_tag,                   GetOnSet::GetClimateState,        0},
#ifdef BUILD_SCHEDULES
            {BLE_CarServer_VehicleAction::ADD_CHARGE_SCHEDULE,              "addChargeSchedule",         AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_addChargeScheduleAction_tag,            GetOnSet::GetChargeScheduleState, 0},
            {BLE_CarServer_VehicleAction::GET_PRECONDITION_SCHEDULE_STATE,  "getPreconditionScheduleState",AllowedMsg::GetVehicleDataMessage,CarServer_GetVehicleData_getPreconditioningScheduleState_tag, GetOnSet::Invalid,                0},
            {BLE_CarServer_VehicleAction::ADD_PRECONDITION_SCHEDULE,        "addPreconditionSchedule",   AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_addPreconditionScheduleAction_tag,      GetOnSet::GetPreconditionScheduleState, 0},
            {BLE_CarServer_VehicleAction::DEL_PRECONDITION_SCHEDULE,        "delPreconditionSchedule",   AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_removePreconditionScheduleAction_tag,   GetOnSet::GetPreconditionScheduleState, 0},
            {BLE_CarServer_VehicleAction::SET_SCHEDULED_DEPARTURE,          "setScheduledDeparture",     AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_scheduledDepartureAction_tag,           GetOnSet::GetChargeState,         0},
            {BLE_CarServer_VehicleAction::SET_SCHEDULED_CHARGING,           "setScheduledCharging",      AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_scheduledChargingAction_tag,            GetOnSet::GetChargeState,         0},
#endif // BUILD_SCHEDULES
            {BLE_CarServer_VehicleAction::SET_SEAT_HEATER,                  "setSeatHeater",             AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_hvacSeatHeaterActions_tag,              GetOnSet::GetClimateState,        0},
            {BLE_CarServer_VehicleAction::SET_AUTO_SEAT_CLIMATE,            "setAutoSeatClimate",        AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_autoSeatClimateAction_tag,              GetOnSet::GetClimateState,        0},
            {BLE_CarServer_VehicleAction::GET_SOFTWARE_UPDATE_STATE,        "getSoftwareUpdateState",    AllowedMsg::GetVehicleDataMessage, CarServer_GetVehicleData_getSoftwareUpdateState_tag,           GetOnSet::Invalid,               13},
            {BLE_CarServer_VehicleAction::SET_CLIMATE_KEEPER,               "setClimateKeeper",          AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_hvacClimateKeeperAction_tag,            GetOnSet::GetClimateState,        0},
            {BLE_CarServer_VehicleAction::INSTALL_SOFTWARE_UPDATE,          "installSoftwareUpdate",     AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_vehicleControlScheduleSoftwareUpdateAction_tag, GetOnSet::GetSoftwareUpdateState, 0},
            {BLE_CarServer_VehicleAction::CANCEL_SOFTWARE_UPDATE,           "cancelSoftwareUpdate",      AllowedMsg::VehicleActionMessage,  CarServer_VehicleAction_vehicleControlCancelSoftwareUpdateAction_tag,   GetOnSet::GetSoftwareUpdateState, 0},
        }};
        static_assert(ACTION_SPECIFICS.size() == static_cast<std::size_t>(BLE_CarServer_VehicleAction::_COUNT), "ACTION_SPECIFICS size does not match BLE_CarServer_VehicleAction");
        static const char *const TAG                        = "tesla_ble_vehicle";
        static const char *nvs_key_infotainment             = "tk_infotainment";
        static const char *nvs_key_vcsec                    = "tk_vcsec";
        static const char *const SERVICE_UUID               = "00000211-b2d1-43f0-9b88-960cebf8b91e";
        static const char *const READ_UUID                  = "00000213-b2d1-43f0-9b88-960cebf8b91e";
        static const char *const WRITE_UUID                 = "00000212-b2d1-43f0-9b88-960cebf8b91e";
        static const int PRIVATE_KEY_SIZE                   = 228;
        static const int PUBLIC_KEY_SIZE                    = 65;
        static const int MAX_BLE_MESSAGE_SIZE               = 4096; // Max size of a BLE message
        static const int RX_TIMEOUT                         = 1 * 1000; // Timeout interval between receiving chunks of a message (1s)
        static const int MAX_LATENCY                        = 4 * 1000; // Max allowed error when syncing vehicle clock (4s)
        static const int BLOCK_LENGTH                       = 20; // BLE MTU is 23 bytes, so we need to split the message into chunks (20 bytes as in vehicle_command)
        static const int MAX_RETRIES                        = 5; // Max number of retries for a command
        static const int COMMAND_TIMEOUT                    = 30 * 1000; // Overall timeout for a command (30s)
        static const uint32_t CLOSURES_FOLLOWUP_POLL_PERIOD = 8 * 1000; // Min interval between closures follow-up polls (8s)

        enum class BLECommandState
        {
            IDLE,
            WAITING_FOR_VCSEC_AUTH,
            WAITING_FOR_VCSEC_AUTH_RESPONSE,
            WAITING_FOR_INFOTAINMENT_AUTH,
            WAITING_FOR_INFOTAINMENT_AUTH_RESPONSE,
            WAITING_FOR_WAKE,
            WAITING_FOR_WAKE_RESPONSE,
            WAITING_FOR_LOCK_RESPONSE,
            READY,
            WAITING_FOR_RESPONSE,
            WAITING_FOR_GET_POST_SET
        };
        struct BLECommand
        {
            UniversalMessage_Domain domain;
            std::function<int()> execute;
            std::string execute_name;
            BLE_CarServer_VehicleAction action; // Only used for Infotainment domain to store the detailed request made
            BLECommandState state;
            uint32_t started_at = millis();
            uint32_t last_tx_at = 0;
            uint8_t retry_count = 0;
            int done_times = 0; // Used to count if something has been done and how many times

            BLECommand(UniversalMessage_Domain d, std::function<int()> e, std::string n = "", BLE_CarServer_VehicleAction a = BLE_CarServer_VehicleAction::DO_NOTHING)
                : domain(d), execute(e), execute_name(n), action(a), state(BLECommandState::IDLE) {}
        };
        struct BLETXChunk
        {
            std::vector<unsigned char> data;
            esp_gatt_write_type_t write_type;
            esp_gatt_auth_req_t auth_req;
            uint32_t sent_at = millis();
            uint8_t retry_count = 0;

            BLETXChunk(std::vector<unsigned char> d, esp_gatt_write_type_t wt, esp_gatt_auth_req_t ar)
                : data(d), write_type(wt), auth_req(ar) {}
        };
        struct BLERXChunk
        {
            std::vector<unsigned char> buffer;
            uint32_t received_at = millis();

            BLERXChunk(std::vector<unsigned char> b)
                : buffer(std::move(b)) {}
            BLERXChunk(const unsigned char* begin, const unsigned char* end)
                : buffer(begin, end) {}
        };
        struct BLEResponse
        {
            // universal message
            UniversalMessage_RoutableMessage message;
            uint32_t received_at = millis();

            BLEResponse(UniversalMessage_RoutableMessage m)
                : message(m) {}
        };
        typedef enum // connected, disconnected, disconnected and Unknowns have been set
        {
            BleConnected,
            BleDisconnected,
            BleDisconnectedUnknownsSet
        } BleConnectedStatus;
        typedef enum // connected, disconnected, disconnected and Unknowns have been set
        {
            NotCharging,
            ChargingJustStarted,
            ChargingOngoing
        } ChargingStatus;

        enum class BinarySensorId : uint8_t {
            IsAsleep,
            IsUnlocked,
            IsUserPresent,
            IsChargeFlapOpen,
            IsBootOpen,
            IsFrunkOpen,
            IsClimateOn,
#ifdef BUILD_SCHEDULES
            IsBatteryHeaterOn,
            IsPreconditioning,
#endif // BUILD_SCHEDULES
            WindowsState,
            FrontDriverWindow,
            FrontPassengerWindow,
            RearDriverWindow,
            RearPassengerWindow,
            SoftwareUpdateAvailable,
            Count
        };
        enum class TextSensorId : uint8_t {
            ShiftState,
            DefrostState,
            ChargingState,
            ChargePortLatchState,
            LastUpdate,
            SoftwareUpdateState,
            SoftwareUpdateVersion,
            FrontDriverDoorClosureState,
            FrontPassengerDoorClosureState,
            RearDriverDoorClosureState,
            RearPassengerDoorClosureState,
            FrontTrunkClosureState,
            RearTrunkClosureState,
            TyrePressureWarning,
            ChargeLimitReason,
            Count
        };
        enum class NumericSensorId : uint8_t {
            ChargeState,
            Odometer,
            ChargeCurrent,
            ChargeVoltage,
            ChargePower,
            MaxSoc,
            MaxAmps,
            MinsToLimit,
            BatteryRange,
            InternalTemp,
            ExternalTemp,
            ChargeEnergyAdded,
            ChargeDistanceAdded,
            TpmsFl,
            TpmsFr,
            TpmsRl,
            TpmsRr,
            BleDisconnectedTime,
            ChargerPhases,
            ChargeRate,
            DriverTemp,
            SoftwareUpdateDownloadProgress,
            SoftwareUpdateInstallProgress,
            ChargeCurrentRequestMax,
            Count
        };

        class TeslaBLEClimate;
        class TeslaBLEVehicle : public PollingComponent,
                                public ble_client::BLEClientNode,
                                public esphome::api::CustomAPIDevice
        {
        public:
            int post_wake_poll_time_;
            int poll_data_period_;
            int poll_asleep_period_;
            int poll_charging_period_;
            int car_just_woken_ = 0;
            bool previous_asleep_state_ = false;
            bool one_off_update_ = false;
            int car_wake_time_;
            int last_infotainment_poll_time_;
            int esp32_just_started_ = 0;
            int car_is_charging_ = NotCharging;
            bool do_poll_ = false;
            BleConnectedStatus ble_disconnected_ = BleDisconnected;
            int ble_disconnected_time_;
            int ble_disconnected_min_time_;
            int fast_poll_if_unlocked_ = 1; // != 0 enables fast polling
            int allow_setting_schedules_ =0;
            Keys_Role key_role_ = Keys_Role_ROLE_DRIVER; // role requested when pairing
            int number_updates_since_connection_ = 0;
            UniversalMessage_RoutableMessage read_queue_message_;
            CarServer_Response static_carserver_response_;
            unsigned char static_message_buffer_[UniversalMessage_RoutableMessage_size];
            CarServer_Action actions_action_message_;
            CarServer_HvacSeatHeaterActions_HvacSeatHeaterAction actions_seat_heater_action_;
            CarServer_AutoSeatClimateAction_CarSeat actions_auto_seat_climate_carseat_;
            /*
            * Tracks the Infotainment connection status. In theory it goes Unknown when the car is away but it can also happen if the
            * BLE connection drops for long enough. If it recovers the car is likely to be asleep and so Infotainment sensors will remain
            * unknown. We therefore need to wake the car but we also need to avoid waking the car too frequently.
            */
            bool infotainment_state_unknown_ = false;
            uint32_t last_wake_attempt_{0};
            static constexpr uint32_t WAKE_COOLDOWN = 30UL * 60UL * 1000UL;
            static constexpr float MIN_CLIMATE_TEMP = 15.0f;
            static constexpr float MAX_CLIMATE_TEMP = 28.0f;

            //BLETXChunk static_tx_chunk_;
            //BLERXChunk static_rx_chunk_;

            TeslaBLEVehicle();
            void setup() override;
            void loop() override;
            void update() override;
            void gattc_event_handler(esp_gattc_cb_event_t event, esp_gatt_if_t gattc_if,
                                     esp_ble_gattc_cb_param_t *param) override;
            void dump_config() override;
            void set_vin(const char *vin);
            void set_key_role(Keys_Role key_role) { this->key_role_ = key_role; }
            void load_polling_parameters (const int post_wake_poll_time, const int poll_data_period,
                                          const int poll_asleep_period, const int poll_charging_period,
                                          const int ble_disconnected_min_time, const int fast_poll_if_unlocked,
                                          const int wake_on_boot, const int allow_setting_schedules);
            void process_command_queue();
            void process_response_queue();
            void process_ble_read_queue();
            void process_ble_write_queue();
            void invalidateSession(UniversalMessage_Domain domain);

            void regenerateKey();
            int startPair(void);
            int nvs_save_session_info(const Signatures_SessionInfo &session_info, const UniversalMessage_Domain domain);
            int nvs_load_session_info(Signatures_SessionInfo *session_info, const UniversalMessage_Domain domain);
            int nvs_initialize_private_key();

            int handleInfoCarServerResponse (const CarServer_Response &carserver_response);
            int handleSessionInfoUpdate     (const UniversalMessage_RoutableMessage &message, UniversalMessage_Domain domain);
            int handleVCSECVehicleStatus    (const VCSEC_VehicleStatus &vehicleStatus);

            int wakeVehicle(void);
            int lockVehicle (VCSEC_RKEAction_E lock);
            int moveClosure (int moveWhat, VCSEC_ClosureMoveType_E moveType);
            void publishBinaryClosureState (BinarySensorId sensor, VCSEC_ClosureState_E state);
            void placeAtFrontOfQueue (UniversalMessage_Domain domain, std::function<int()> execute, std::string execute_name, BLE_CarServer_VehicleAction action = BLE_CarServer_VehicleAction::DO_NOTHING);
    
            int sendVCSECActionMessage (VCSEC_RKEAction_E action);
            int sendVCSECClosureMoveRequestMessage (int moveWhat, VCSEC_ClosureMoveType_E moveType);
            int sendCarServerVehicleActionMessage (BLE_CarServer_VehicleAction action, int param, uint64_t long_param = 0);
            int setClimateTemp (float temp_celsius);
            int sendSessionInfoRequest (UniversalMessage_Domain domain);
            int sendVCSECInformationRequest (void);
            void enqueueVCSECInformationRequest (bool force = false);
#ifdef BUILD_SCHEDULES
            int actions_setChargeSchedule (
                                           std::string id,
                                           std::string name,
                                           int days_of_week,
                                           bool start_enabled,
                                           int start_time,
                                           bool end_enabled,
                                           int end_time,
                                           bool one_time,
                                           bool enabled,
                                           float latitude,
                                           float longitude
                                          );
            int actions_setPreconditionSchedule (
                                           std::string id,
                                           std::string name,
                                           int days_of_week,
                                           int precondition_time,
                                           bool one_time,
                                           bool enabled,
                                           float latitude,
                                           float longitude
                                          );
            int actions_setScheduledDeparture (
                                           bool enabled,
                                           int departure_time,
                                           int preconditioning_policy,
                                           int off_peak_policy,
                                           int off_peak_end_time
                                          );
            int actions_deleteSchedule (BLE_CarServer_VehicleAction action, std::string id);
            int actions_startPreconditioning (float temperature);
#endif // BUILD_SCHEDULES
            int actions_queueBuiltAction (BLE_CarServer_VehicleAction action, std::function<void(CarServer_VehicleAction&)> fill);
            int actions_buildCarServerGetVehicleDataMessage(pb_byte_t *output_buffer, size_t *output_length, int which_get);
            int actions_buildCarServerVehicleActionMessage (int32_t parameter, pb_byte_t *output_buffer, size_t *output_length, int which_tag, uint64_t long_param = 0);
            void set_compression (const std::string &compression);

            int wake_on_boot_                     = 0; // != 0 wakes car on device boot
            uint32_t last_closures_followup_poll_ = 0; // millis() of the last closures follow-up poll

            int writeBLE(const unsigned char *message_buffer, size_t message_length, esp_gatt_write_type_t write_type, esp_gatt_auth_req_t auth_req);
            inline void pop_command_and_tidy_up ()
            /*
            *   Processing of the current command has completed (including it failing). It needs to be popped off the queue
            *   and any other tidying up carried out (eg emptying the read and response queues).
            */
            {
                command_queue_.pop();
                ble_read_buffer_.clear();               // Clear anything that's been received and not processed
                if (!response_queue_.empty())           // Empty the response queue if there's anything in it
                {
                    response_queue_.pop();
                }
            }
            inline pb_size_t get_charging_state_raw () const
            {
                return charging_state_raw_;
            }
            inline const ActionMessageDetail& get_action_detail (BLE_CarServer_VehicleAction action)
            { // Get the entry in the ACTION_SPECIFICS table corresponding to the action (we can't be sure of the order)
                return ACTION_SPECIFICS[static_cast<size_t>(action)];
            }
            // sensors
            void setUnknown ();
            template<typename E>
            constexpr auto to_underlying (E e) noexcept
            {
                static_assert (std::is_enum_v<E>, "to_underlying requires an enum type");
                return static_cast<std::underlying_type_t<E>>(e);
            }

            template<typename T, typename V>
            inline void publish_if (T* sensor, const V& value) {
                if (sensor) sensor->publish_state (value);
            }
            inline void publishSensor (BinarySensorId id, bool value) {
                publish_if (binary_sensors_[static_cast<size_t>(id)], value);
            }
            inline void publishSensor (TextSensorId id, const std::string& value) {
                publish_if (text_sensors_[static_cast<size_t>(id)], value);
                /*
                * Setting an infotainment sensor's state clearly implies it's not unknown. Beware of doing this for any as
                * some sensors are set by the VCSEC system or just as diagnostics. Only text sensors are Infotainment only.
                */
                infotainment_state_unknown_ = false;
            }
            inline void publishSensor (NumericSensorId id, float value) {
                publish_if (numeric_sensors_[static_cast<size_t>(id)], value);
            }
            inline void publishUnknown (BinarySensorId id)
            {
                auto *s = binary_sensors_[static_cast<size_t>(id)];
                if (s != nullptr)
                s->invalidate_state();
            } 
            void set_binary_sensor (BinarySensorId id, binary_sensor::BinarySensor* s) {
                binary_sensors_[static_cast<size_t>(id)] = s;
            }
            void set_text_sensor (TextSensorId id, text_sensor::TextSensor* s) {
                text_sensors_[static_cast<size_t>(id)] = s;
            }
            void set_numeric_sensor (NumericSensorId id, sensor::Sensor* s) {
                numeric_sensors_[static_cast<size_t>(id)] = s;
            }
            void set_charger_switch (switch_::Switch *sw) {
                charger_switch_ = sw;
            }
            void set_defrost_switch (switch_::Switch *sw) {
                defrost_switch_ = sw;
            }
            void set_cabin_overheat_select (select::Select *sel) {
                cabin_overheat_select_ = sel;
            }
            void set_cabin_overheat_temp_select (select::Select *sel) {
                cabin_overheat_temp_select_ = sel;
            }
            void set_seat_heater_front_left_select (select::Select *sel) {
                seat_heater_front_left_select_ = sel;
            }
            void set_seat_heater_front_right_select (select::Select *sel) {
                seat_heater_front_right_select_ = sel;
            }
            void set_seat_heater_rear_left_select (select::Select *sel) {
                seat_heater_rear_left_select_ = sel;
            }
            void set_seat_heater_rear_center_select (select::Select *sel) {
                seat_heater_rear_center_select_ = sel;
            }
            void set_seat_heater_rear_right_select (select::Select *sel) {
                seat_heater_rear_right_select_ = sel;
            }
            void set_climate (TeslaBLEClimate *climate) {
                climate_ = climate;
            }
            inline static constexpr std::array<std::pair<int, const char*>, 4> SEAT_HEATER_LEVEL_MAP {{
                // The car reports seat heater levels as plain integers in ClimateState (there are no tag constants for them)
                {0, "Off"},
                {1, "Low"},
                {2, "Medium"},
                {3, "High"},
            }};
            std::string lookup_seat_heater_level (int level)
            {
                for (const auto& [map_level, label] : SEAT_HEATER_LEVEL_MAP)
                {
                    if (map_level == level)
                        return label;
                }
                return "Unknown"; // Must be one of the select's options
            }
            inline static constexpr std::pair<int, const char*> SHIFT_MAP[] = {
                {CarServer_ShiftState_Invalid_tag,  "Invalid"},
                {CarServer_ShiftState_P_tag,        "P"},
                {CarServer_ShiftState_R_tag,        "R"},
                {CarServer_ShiftState_N_tag,        "N"},
                {CarServer_ShiftState_D_tag,        "D"},
                {CarServer_ShiftState_SNA_tag,      "SNA"},
            };
            std::string lookup_shift_state (int state)
            {
                for (const auto& entry : SHIFT_MAP)
                {
                    if (entry.first == state)
                        return entry.second;
                }
                return "Shift state look up error";
            }
            inline static constexpr std::pair<int, const char*> DEFROST_MAP[] = {
                {CarServer_ClimateState_DefrostMode_Off_tag,    "Off"},
                {CarServer_ClimateState_DefrostMode_Normal_tag, "Normal"},
                {CarServer_ClimateState_DefrostMode_Max_tag,    "Max"},
            };
            std::string lookup_defrost_state (int state)
            {
                for (const auto& entry : DEFROST_MAP)
                {
                    if (entry.first == state)
                        return entry.second;
                }
                return "Defrost state look up error";
            }
            inline static constexpr std::pair<int, const char*> CHARGING_STATE_MAP[] = {
                {CarServer_ChargeState_ChargingState_Unknown_tag,       "Unknown"},
                {CarServer_ChargeState_ChargingState_Disconnected_tag,  "Disconnected"},
                {CarServer_ChargeState_ChargingState_NoPower_tag,       "No Power"},
                {CarServer_ChargeState_ChargingState_Starting_tag,      "Starting"},
                {CarServer_ChargeState_ChargingState_Charging_tag,      "Charging"},
                {CarServer_ChargeState_ChargingState_Complete_tag,      "Complete"},
                {CarServer_ChargeState_ChargingState_Stopped_tag,       "Stopped"},
                {CarServer_ChargeState_ChargingState_Calibrating_tag,   "Calibrating"},
            };
            std::string lookup_charging_state (int state)
            {
                for (const auto& entry : CHARGING_STATE_MAP)
                {
                    if (entry.first == state)
                        return entry.second;
                }
                return "Charging state look up error";
            }
            inline static constexpr std::pair<int, const char*> CHARGE_LIMIT_REASON_MAP[] = {
                {CarServer_ChargeState_ChargeLimitReason_ChargeLimitReasonUnknown,     "Unknown"},
                {CarServer_ChargeState_ChargeLimitReason_ChargeLimitReasonNone,        "None"},
                {CarServer_ChargeState_ChargeLimitReason_ChargeLimitReasonEvse,        "Charger"},
                {CarServer_ChargeState_ChargeLimitReason_ChargeLimitReasonBattTempLow, "Low battery temperature"},
                {CarServer_ChargeState_ChargeLimitReason_ChargeLimitReasonHighSoc,     "High charge level"},
                {CarServer_ChargeState_ChargeLimitReason_ChargeLimitReasonCabin,       "Cabin"},
            };
            std::string lookup_charge_limit_reason (int reason)
            {
                for (const auto& entry : CHARGE_LIMIT_REASON_MAP)
                {
                    if (entry.first == reason)
                        return entry.second;
                }
                return "Charge limit reason look up error";
            }
            inline static constexpr std::pair<int, const char*> CHARGE_PORT_LATCH_STATE_MAP[] = {
                {CarServer_ChargePortLatchState_SNA_tag,        "SNA"},
                {CarServer_ChargePortLatchState_Disengaged_tag, "Disengaged"},
                {CarServer_ChargePortLatchState_Engaged_tag,    "Engaged"},
                {CarServer_ChargePortLatchState_Blocking_tag,   "Blocking"},
            };
            std::string lookup_charge_port_latch_state (int state)
            {
                for (const auto& entry : CHARGE_PORT_LATCH_STATE_MAP)
                {
                    if (entry.first == state)
                        return entry.second;
                }
                return "Charge port latch state look up error";
            }
            inline static constexpr std::pair<int, const char*> CLOSURE_STATE_MAP[] = {
                {VCSEC_ClosureState_E_CLOSURESTATE_CLOSED,         "Closed"},
                {VCSEC_ClosureState_E_CLOSURESTATE_OPEN,           "Open"},
                {VCSEC_ClosureState_E_CLOSURESTATE_AJAR,           "Ajar"},
                {VCSEC_ClosureState_E_CLOSURESTATE_UNKNOWN,        "Unknown"},
                {VCSEC_ClosureState_E_CLOSURESTATE_FAILED_UNLATCH, "Failed unlatch"},
                {VCSEC_ClosureState_E_CLOSURESTATE_OPENING,        "Opening"},
                {VCSEC_ClosureState_E_CLOSURESTATE_CLOSING,        "Closing"},
            };
            
            std::string lookup_closure_state(int state)
            {
                for (const auto& entry : CLOSURE_STATE_MAP)
                {
                    if (entry.first == state)
                        return entry.second;
                }
                return "Closure state lookup error";
            }
#ifdef BUILD_SCHEDULES
            std::string days_to_string (int32_t days)
            {
                static const char *const names[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
                std::string result;
                for (int i = 0; i < 7; i++)
                {
                    if (days & (1 << i))
                    {
                        if (!result.empty())
                            result += ", ";
                        result += names[i];
                    }
                }
                return result;
            }
            static uint64_t parse_schedule_id (const std::string& id)
            { // Returns 0 if id is empty or not a number
                if (id.empty())
                    return 0;
                char *end = nullptr;
                uint64_t value = strtoull (id.c_str(), &end, 10);
                return (end != nullptr && *end == '\0') ? value : 0;
            }
            static std::string json_escape (const char *s)
            {
                std::string out;
                for (; *s; s++)
                {
                    if ((*s == '"') || (*s == '\\'))
                        out += '\\';
                    if (static_cast<unsigned char>(*s) >= 0x20)
                        out += *s;
                }
                return out;
            }
#endif // BUILD_SCHEDULES
        protected:
            std::queue<BLERXChunk> ble_read_queue_;
            std::queue<BLEResponse> response_queue_;
            std::queue<BLETXChunk> ble_write_queue_;
            std::queue<BLECommand> command_queue_;

            TeslaBLE::Client *tesla_ble_client_;
            uint32_t storage_handle_;
            uint16_t handle_;
            uint16_t read_handle_{0};
            uint16_t write_handle_{0};
            pb_size_t charging_state_raw_ {CarServer_ChargeState_ChargingState_Unknown_tag}; // We need the raw state as the text could be translated
            std::string schedules_json_;

            espbt::ESPBTUUID service_uuid_;
            espbt::ESPBTUUID read_uuid_;
            espbt::ESPBTUUID write_uuid_;

            // sensors
            std::array<binary_sensor::BinarySensor*, static_cast<size_t>(BinarySensorId::Count)> binary_sensors_{};

            std::array<text_sensor::TextSensor*, static_cast<size_t>(TextSensorId::Count)> text_sensors_{};

            std::array<sensor::Sensor*, static_cast<size_t>(NumericSensorId::Count)> numeric_sensors_{};

            switch_::Switch *charger_switch_{nullptr};
            switch_::Switch *defrost_switch_{nullptr};
            select::Select  *cabin_overheat_select_{nullptr};
            select::Select  *cabin_overheat_temp_select_{nullptr};
            select::Select  *seat_heater_front_left_select_{nullptr};
            select::Select  *seat_heater_front_right_select_{nullptr};
            select::Select  *seat_heater_rear_left_select_{nullptr};
            select::Select  *seat_heater_rear_center_select_{nullptr};
            select::Select  *seat_heater_rear_right_select_{nullptr};
            TeslaBLEClimate *climate_{nullptr};
            std::vector<unsigned char> ble_read_buffer_;

            bool key_ready_ = false;
            bool initializeFlash();
            bool openNVSHandle();
            int  initializePrivateKey();
            int  generateAndStoreKey();
            void loadSessionInfo();
            void loadDomainSessionInfo(UniversalMessage_Domain domain);
        };

    } // namespace tesla_ble_vehicle
} // namespace esphome
