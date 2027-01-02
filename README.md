# ESPHome Tesla BLE

[![GitHub Release][releases-shield]][releases]
[![GitHub Activity][commits-shield]][commits]
[![Last Commit][last-commit-shield]][commits]
[![Platform][platform-shield]](https://github.com/esphome)

This project [PedroKTFC/esphome-tesla-ble](https://github.com/PedroKTFC/esphome-tesla-ble) lets you use an ESP32 device to manage charging a Tesla vehicle over BLE. It is a fork of the [yoziru/esphome-tesla-ble](http://github.com/yoziru/esphome-tesla-ble) and uses a similar fork of the [yoziru/tesla-ble](http://github.com/yoziru/tesla-ble) library.

The images below show some of the sensors and controls available. There are now so many that updated images would become hard to read but there is a complete list [below](https://github.com/PedroKTFC/esphome-tesla-ble/blob/dev/README.md#features).

| Controls | Sensors-1 | Sensors-2| Diagnostic |
| - | - | - | - |
| <img src="./docs/ha-controls.png"> | <img src="./docs/ha-sensors1.png"> | <img src="./docs/ha-sensors2.png"> | <img src="./docs/ha-diagnostic.png"> |

## If it doesn't build

I've put this section at the start because it seems people don't always read all the way to the end! So please read this section at least.

Note this section is a little out of date. The precise mechanisms within the ESPHome app in Home Assistant have changed although the actual instructions are still applicable. Hunt around and you'll find them. Raise an issue if you still have problems. One day I might update this secion!
> [!TIP]
> **Always** start from the example yaml [`tesla-ble.example.yml`](./tesla-ble.example.yml). This has been tested many times and should work in almost every case.

If the build fails, try the following (assuming you're building using the Home Assistant ESPHome builder):
- In the ESPHome builder UI, clean the build files (as shown in the image below) and try installing again. If that doesn't work, try the next step.

&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp; <img width="35%" alt="image" src="https://github.com/user-attachments/assets/17b8a954-9af1-4c0b-9f64-bc0f5405f93c" />

- Again in the ESPHome builder UI, click on the CLEAN ALL option and try installing again (as shown in the image below). If that still doesn't work, try the next step.

&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp; <img width="40%" alt="Untitled" src="https://github.com/user-attachments/assets/43ede5f6-4e42-4124-ae22-9024a29b1754" />

- Uninstall and install the ESPHome add-on and try installing again.

&nbsp;&nbsp;&nbsp;&nbsp;&nbsp;&nbsp; <img width="25%" alt="image" src="https://github.com/user-attachments/assets/9700c133-4f2c-494a-8a42-4d4ab1d83942" />

> [!TIP]
> If these don't work, raise an issue and include a copy of your yaml and that part of your log that shows the error and I'll try to work out what's going wrong. (If you don't provide these, I'm afraid I'll simply ask you for them in the issue, I can't help without any information.)

## Features

### Controls

These are implemented as switches, covers, buttons or numbers. Where indicated, these use the current sensor value for the control (but be aware that changing a value/state has a delay before it is reflected in the corresponding sensor - it takes time to send the messages to the vehicle to make the control and then read back the new value - it might look like the control has been rejected as the value reverts to the previous value; be patient!).

- Open/close boot (cover)
- Open/close charge port flap. Uses current sensor value (cover)
- Turn on/off charger (switch)
- Set charging amps (number)
- Set charging limit (%).  Uses current sensor value (number)
- Turn on/off climate. Uses current sensor value (switch). Deprecated — replaced by Climate control. This is disabled by default.
- Turn on/off defrost. Uses current sensor value (switch). Deprecated — replaced by Climate control. This is disabled by default.
- Flash lights (button)
- Open frunk. Open only (cover)
- Lock/unlock the car (lock)
- Turn on/off sentry mode
- Sound horn (button)
- Turn on/off steering wheel heater (switch)
- Unlatch driver door (button). This is disabled by default as it cannot be undone (eg if you're on holiday and, say your car is on your drive, if you accidentally action this button your driver door will unlatch and you can only re-close it physically!) 
- Unlock charge port (button)
- Vent/close windows (cover)
- Wake up vehicle (button)
- Set climate temperature (number). Note this sets both the driver and passenger temperatures. Deprecated — replaced by Climate control. This is disabled by default.
- Media next track (button). This is disabled by default.
- Media previous track (button). This is disabled by default.
- Media play/plause (button). This is disabled by default.
- Low power mode (switch). This is disabled by default. Note the status is not reported by the car so its status is not reliable. Switching it On or Off will nevertheless cause the request to be sent to the car.
- Keep accessory power on (switch). This is disabled by default. Note the status is not reported by the car so its status is not reliable. Switching it On or Off will nevertheless cause the request to be sent to the car.
- Cabin overheat protection (selector). Options are `Off, On, Fan, Unknown` (Unknown cannot be selected, it's here purely to enable a status of `Unknown` - a limitation of ESPHome). Note this control also reflects the current status, there is no equivalent sensor. This is disabled by default.
- Cabin overheat limit (selector) - does not work for all Tesla software versions, an error will be recorded in the log if so. Options are `Low, Medium, High, Unknown` (Unknown cannot be selected, it's here purely to enable a status of `Unknown` - a limitation of ESPHome). Note this control also reflects the current status, there is no equivalent sensor. This is disabled by default.
- Seat heaters for front left, front right, rear left, rear center, and rear right (selectors). Options for front seats are `Off, Low, Medium, High, Auto, Unknown`; rear seats are `Off, Low, Medium, High, Unknown` (Unknown cannot be selected, it's here purely to enable a status of `Unknown` - a limitation of ESPHome). Note this control also reflects the current status, there is no equivalent sensor. Turning on any seat heater will automatically turn on climate first if it is currently off. This is disabled by default.
- Climate control (climate). Provides combined HVAC on/off (`Off` / `Heat/Cool`), interior temperature reading, 0.5 °C target temperature control (sets both driver and passenger temperatures), and presets (`None`, `Keep`, `Dog`, `Camp`, `Defrost`). Reflects the current climate state reported by the vehicle.
### Vehicle Information Sensors

There are two categories, those available even when asleep and those only when awake.

- Always available:
  - Asleep/awake
  - Doors locked/unlocked
  - User present/not present
- Only when awake:
  - Boot state (open/closed)
  - Charge current (Amps)
  - Charge distance added (miles)
  - Charge energy added (kWh)
  - Charging flap (open/closed)
  - Charge level (%)
  - Charge limit (%)
  - Charge power (kW)
  - Charge power calculated (kW). Calculation is: charge current x charge voltage x charge phases. Disabled by default.
  - Charge rate (charging rate in mph/kph). Disabled by default.
  - Charge limit reason (what the car says is limiting the charging speed: None, Charger, Low battery temperature, High charge level or Cabin). Disabled by default.
  - Charge voltage (V)
  - Charger phases (1 or 3). Disabled by default.
  - Charging state (eg Stopped, Charging, Complete)
  - Climate (on/off). Deprecated — replaced by Climate control. Disabled by default.
  - Battery heater (on/off)
  - Preconditioning (on/off)
  - Climate temperature (°C). Note this is actually the driver's temperature setting. Deprecated — replaced by Climate control. Disabled by default.
  - Current limit setting (Amps)
  - Defrost state (on/off). Deprecated — replaced by Climate control. Disabled by default.
  - Doors (locked/unlocked)
  - Exterior temperature (°C)
  - Frunk (open/closed)
  - Interior temperature (°C)
  - Last update (the last time a response was received from the Infotainment system, does not go "Unknown" once a response has been received)
  - Minutes to limit (time to charge limit, multiples of 5 minutes)
  - Odometer (miles)
  - Range (miles)
  - Shift state (eg Invalid, R, N, D)
  - Software update available (Update available/Up-to-date). Disabled by default.
  - Software update download progress (%). Disabled by default.
  - Software update install progress (%). Disabled by default.
  - Software update state. Disabled by default.
  - Software update version. Disabled by default.
  - Tyre pressures (bar). The four sensors - front left, front right, rear left, rear right - are disabled by default.
  - Tyre pressure warning (the wheels for which the car reports a low pressure warning, or None). Disabled by default. 
  - Windows (open/closed)
  - Each window (open/closed). The four sensors - front driver, front passenger, rear driver, rear passenger - are disabled by default.

### Combining software update sensors into a single sensor with attributes

The software update sensors are polled every 13 data polls. To combine these sensors into a single sensor with sensor attributes, see [One Home Assistant sensor with attributes](./docs/software_update_sensor.md).

### Charging-data freshness

For automations that must detect stale charging readings, see the optional [charging freshness package](./docs/charging-freshness.md). It exposes per-field receipt timestamps even when the values stay unchanged.

### Charging and preconditioning schedules

Functionality for charging and preconditioning schedules is not included in the basic build by default. To add this functionality your yaml needs to include the schedules.yml package as shown below:
```
packages:
  remote_package_files:
    url: https://github.com/PedroKTFC/esphome-tesla-ble/
    files:
      - packages/base.yml
      - packages/common.yml
      - packages/project.yml
      - packages/client.yml
      - packages/schedules.yml
```
Please refer to [charging_schedules.md](./docs/charging_schedules.md) and [preconditioning.md](./docs/preconditioning.md) for how to view, add, edit and delete charging and preconditioning (departure) schedules.

### Diagnostics

These are the diagnostic button actions:

- Force data update (wakes the car and reads all sensors)
- Pair BLE key with vehicle
- Regenerate key - will require repairing
- Restart ESP board

There are also several self-explanatory sensors. The `BLE Status` sensor reports if the ESP board is connected to the car. By default this reports the car as disconnected if the car isn't seen for over 30 seconds.
> [!TIP]
> There is a substitution value `ble_presence_timeout` available to change this if you wish. For example, to change it to two  minutes use
> `  ble_presence_timeout: 120s`.

### Configuration

There are five number and two switch actions that allow the dynamic update of the polling parameters (see below). These are disabled by default as I recommend they should be changed through yaml but they are useful for tuning/debugging your setup. If enabled, their setting takes priority over the yaml definition and they are preserved over a reboot. Note there is no equivalent to the `update_interval` parameter - this can still only be updated through yaml (and so a re-build). The following lists them with the equivalent polling parameter:

- Post wake poll time = post_wake_poll_time (number)
- Poll data period = poll_data_period (number)
- Poll asleep period = poll_asleep_period (number)
- Poll charging period = poll_charging_period (number)
- BLE disconnected min time = ble_disconnected_min_time (number)
- Fast poll if unlocked = fast_poll_if_unlocked (switch)
- Wake on boot = wake_on_boot (switch)

## Hardware

- ESP32
- [M5Stack Atom S3](https://docs.m5stack.com/en/core/AtomS3)
- Alternatively, [M5Stack Atom S3-Lite](https://docs.m5stack.com/en/core/AtomS3%20Lite)
- Alternatively, [M5Stack Nano C6](https://docs.m5stack.com/en/core/M5NanoC6)
- USB-C cable to flash conveniently the M5Stack of your choice
- [ESP32 C3 Super Mini](https://www.espboards.dev/esp32/esp32-c3-super-mini/)

See below for build instructions for different board types.

## Usage

### Vehicle data polling

There are several parameters that determine the polling activity which are described in the table below. The polling engine loops every `update_interval` seconds and, as a minimum, polls the car's VCSEC system. All other polls are based on this so that if any of the other parameters are not multiples of `update_interval`, the timings will be longer than expected. For example, if `update_interval` is set to 30s and `poll_data_period` is set to 75s, then the effective `poll_data_period` will be 90s.

| Name | Type | Default | Supported options | Description |
| --- | --- | --- | --- | --- |
|`update_interval`|number|10s|any interval|This is the base polling rate in seconds. **No other polls can happen faster than this even if you configure them shorter.** The base polling checks the overall status using the car’s VCSEC system (Vehicle Controller and Safety Electronics Controller, the central electronic control unit of a Tesla vehicle). It is polled at this rate and does not wake the car when asleep or prevent the car from going to sleep.|
|`post_wake_poll_time`|number|300|>0 seconds|If the vehicle wakes up, it will be detected and the vehicle will be polled for data at a rate specified in `poll_data_period` for at least this number of seconds. After this, polling will fallback to a rate specified in `poll_asleep_period`. E.g. Suppose `post_wake_poll_time`=300, `poll_data_period`=60 and `poll_asleep_period`=120. In this case, when the care awakes, initially data will be polled each 60s for the first 300s. Then polling will continue each 120s.|
|`poll_data_period`|number|60|>0 seconds|The vehicle is polled every this parameter seconds after becoming awake for a period of `post_wake_poll_time` seconds. Note the vehicle can stay awake if this is set too short.|
|`poll_asleep_period`|number|60|>0 seconds|The vehicle is polled every this parameter seconds while being asleep and beyond the `post_wake_poll_time` after awakening. If set too short it can prevent the vehicle falling asleep.|
|`poll_charging_period`|number|10|>0 seconds|While charging, the car can be polled more frequently if desired using this parameter.|
|`ble_disconnected_min_time`|number|300|>0 seconds|Sensors will only be set to *Unknown* if the BLE connection remains disconnected for at least this time (useful if you have a slightly flakey BLE connection to your vehicle). Setting it to zero means sensors will be set to *Unknown* as soon as the BLE connection disconnects.|
|`fast_poll_if_unlocked`|number|0|0, >0|Controls whether fast polls are enabled when unlocked. If the vehicle is unlocked (and `fast_poll_if_unlocked` > 0), it will be polled at `update_interval` until it is locked. This could be useful if you wish to quickly detect a change in the vehicle (for example, I use it to detect when it is put into gear so I can trigger an automation to open my electric gate). Set to 0 to disable, any value > 0 to enable.|
|`wake_on_boot`|number|0|0, >0|Controls whether the car is woken when the board restarts. Set to 0 to not wake, any value > 0 to wake.|
|`ble_compression`|text|none|none, zlib|By default, messages between the board and car are not compressed. If you get overflow errors they may be resolved by setting this parameter to "zlib".|

Note that while a user is present in the car (recall this is a VCSEC status so is polled for even when the car is asleep), polling will occur at `update_interval` and all sensors updated.

## Miles vs Km, bar vs psi etc

By default the car reports distances in miles and pressures in bars, so this integration returns these units. In Home Assistant you can edit any sensor and select the preferred unit of measurement there.

## Pre-requisites

**Recommended path**
- Home Assistant [Add-On Esphome Device Builder](https://esphome.io/guides/getting_started_hassio#installing-esphome-device-builder)

**Alternative**
- Python 3.10+
- GNU Make

## Finding the BLE MAC address of your vehicle

**Recommended path**

Use an appropriate BLE app on your phone (eg BLE Scanner) to scan for the BLE devices nearby (so be close to your car). You should see your car in the list of devices (its name will begin with an 'S') with the MAC address displayed.
Copy and rename `secrets.yaml.example` to `secrets.yaml` and update it with your WiFi credentials (`wifi_ssid` and `wifi_password`) and vehicle VIN (`tesla_vin`) and BLE MAC adress (`ble_mac_address`).

**Note the car's VIN is displayed in the windscreen, the Tesla app and (probably) your registration documents. In my case it begins with "LRW...". It is not the BLE beacon name you get when determining the BLE MAC address.**

**Alternative: find the car from its VIN (new)**

The BLE name of the car is derived from its VIN, so the board can find the MAC address by itself. This is optional and new, so please report how it works for you. If the car isn't found, use the recommended path above.

1. Uncomment the `- packages/find-car.yml` line in your yaml (see [`tesla-ble.example.yml`](./tesla-ble.example.yml)).
1. Remove `ble_mac_address` from your substitutions. If you leave it, it is still the one used, and a warning is shown in the logs if it isn't the address of the car with your VIN.
1. Build and flash the board and put it near the car. If the car isn't found, wake it up (eg open the Tesla app and run any command). When it is found, this is shown in the logs:
    ```log
    [I][tesla_ble_listener]: Found Tesla vehicle | Name: S1a87a5a75f3df858C | MAC: A0:B1:C2:D3:E4:F5
    ```

The address is saved, so it is also known after a reboot. The first time the car is found, the board reboots itself after 30 seconds, so the BLE client starts with the address from the beginning instead of being given it while already running. With this package, `BLE Status` also stays on while the board is connected to the car.

**Alternative: BLE scanner**

Build the scanner in the [`ble-scanner.yml`](./ble-scanner.yml) file. Once built, it will start scanning and print out the MAC address of any Tesla vehicles found in the logs. Building does take some time.

The following is the original method. I have never tried this and I do not maintain the associated file. I therefore do not recommend this but have left it here in case there are any people left who still use it.

1. Copy and rename `secrets.yaml.example` to `secrets.yaml` and update it with your WiFi credentials (`wifi_ssid` and `wifi_password`) and vehicle VIN (`tesla_vin`).
1. Enable the `tesla_ble_listener` package in your yaml by uncommenting the `- packages/listener.yml` line (see [`tesla-ble.example.yml`](./tesla-ble.example.yml)).
1. Build and flash the firmware to your ESP32 device. See the 'Building and flashing ESP32 firmware' section below.
1. Open the ESPHome logs in Home Assistant and wake it up. Watch for the "Found Tesla vehicle" message, which will contain the BLE MAC address of your vehicle.
    > Note: The vehicle must be in range and awake for the BLE MAC address to be discovered. If the vehicle is not awake, open the Tesla app and run any command
    ```log
    [00:00:00][D][tesla_ble_listener:044]: Parsing device: [CC:BB:D1:E2:34:F0]: BLE Device name 1
    [00:00:00][D][tesla_ble_listener:044]: Parsing device: [19:8A:BB:C3:D2:1F]: 
    [00:00:00][D][tesla_ble_listener:044]: Parsing device: [19:8A:BB:C3:D2:1F]:
    [00:00:00][D][tesla_ble_listener:044]: Parsing device: [F5:4E:3D:C2:1B:A0]: BLE Device name 2
    [00:00:00][D][tesla_ble_listener:044]: Parsing device: [A0:B1:C2:D3:E4:F5]: S1a87a5a75f3df858C
    [00:00:00][I][tesla_ble_listener:054]: Found Tesla vehicle | Name: S1a87a5a75f3df858C | MAC: A0:B1:C2:D3:E4:F5
    ```
1. Clean up your environment before the next step by commenting out the `- packages/listener.yml` line again and running
    ```sh
    make clean
    ```
## Building and flashing ESP32 firmware

### Recommended path

For an example ESPHome dashboard, see [`tesla-ble-example.yml`](./tesla-ble.example.yml). Please always start from this. I strongly recommend building this using the ESPHome Device Builder add-on in Home Assistant as this makes building and re-building (eg for updates) much easier.

### Build options

There are a few substitutions that can be changed to affect the build. The following table lists the key ones. [`tesla-ble-example.yml`](./tesla-ble.example.yml) shows how they are used.
| Name | Default | Supported options | Description |
| --- | --- | --- | --- |
|`ota_mode`|password|password, encryption|Enables builds to use the encryption option, thereby saving memory, or the password option. For historical reasons password is the current default. Used in:<br>`ota:1`<br>`  - !include ota-${ota_mode}.yml`|
|`board`|esp32dev|See the [`wiki`](https://github.com/PedroKTFC/esphome-tesla-ble/wiki/How-to-build-for-different-board-types) for examples|Enables builds to use a different board type. Used in:<br>`esp32:`<br>`  board: $board`|
|`variant`|ESP32|See the [`wiki`](https://github.com/PedroKTFC/esphome-tesla-ble/wiki/How-to-build-for-different-board-types) for examples|Enables builds to use a different variant type. Used in:<br>`esp32:`<br>`  variant: $variant`|


### Board types

Various board types have been shown to work with this project. Always start from [`tesla-ble-example.yml`](./tesla-ble.example.yml). Some boards require additional/changed yaml, please refer to the [`wiki`](https://github.com/PedroKTFC/esphome-tesla-ble/wiki/How-to-build-for-different-board-types).

The [`tesla-ble-example.yml`](./tesla-ble.example.yml) file is setup to be used with a standard ESP32 device.

**Alternative**

The following are instructions if you use `make`. I have never used these so cannot vouch for their accuracy (as I said above, it's far easier to use the ESPHome Device Builder add-on in Home Assistant). I welcome any feedback on improving/correcting these instructions - please raise an issue for it.

1. Connect your ESP32 device to your computer via USB
1. Copy and rename `secrets.yaml.example` to `secrets.yaml` and update it with your WiFi credentials (`wifi_ssid` and `wifi_password`) and vehicle details (`ble_mac_address` and `tesla_vin`)
1. Build the image with [ESPHome](https://esphome.io/guides/getting_started_command_line.html). Copy `tesla-ble.example.yml` to `tesla-ble.yml`, set your API encryption key in it and, for other boards, the `board`, `variant` and `flash_size` substitutions.

    ```sh
    make compile
    ```

1. Upload/flash the firmware to the board.

    ```sh
    make upload
    ```

1. After flashing, you can use the log command to monitor the logs from the device. The host suffix is the last part of the device name in the ESPHome dashboard (e.g. `5b2ac7`).

    ```sh
    make logs HOST_SUFFIX=-5b2ac7
    ```

1. For updating your device, you can OTA update over local WiFi using the same host suffix:

    ```sh
    make upload HOST_SUFFIX=-5b2ac7
    ```

> Note: the make commands are just a wrapper around the `esphome` command. You can also use the `esphome` commands directly if you prefer (e.g. `esphome compile tesla-ble.yml`)

## Adding the device to Home Assistant

1. In Home Assistant, go to Settings > Devices & Services. If your device is discovered automatically, you can add it by clicking the "Configure" button by the discovered device. If not, click the "+ Add integration" button and select "ESPHome" as the integration and enter the IP address of your device.
2. Enter the API encryption key from the `secrets.yaml` file when prompted.
3. That's it! You should now see the device in Home Assistant and be able to control it.

## Pairing the BLE key with your vehicle

1. Make sure your ESP32 device is close to the car (check the "BLE Signal" sensor) and the BLE MAC address and VIN in `secrets.yaml` is correct. IT IS ESSENTIAL THESE ARE CORRECT - YOUR CAR WILL NOT PAIR OTHERWISE.
1. Get into your vehicle
1. In Home Assistant, go to Settings > Devices & Services > ESPHome, choose your Tesla BLE device and click "Pair BLE key"
1. Tap your NFC card to your car's center console
1. A prompt will appear on the screen of your car asking if you want to pair the key
    > Note: if the popup does not appear, you may need to press "Pair BLE key" and tap your card again

    <img src="./docs/vehicle-pair-request.png" width="500">

1. Hit confirm on the screen
1. To verify the key was added, tap Controls > Locks, and you should see a new key named "Unknown device" in the list
1. [optional] Rename your key to "ESPHome BLE" to make it easier to identify

    <img src="./docs/vehicle-locks.png" width="500">

### Key role

By default the key is paired with the **driver** role, i.e. the same rights as a phone key (it can unlock and drive the car). If you only need charging control, you can request the more restricted **charging manager** role instead. The car itself then refuses to unlock or drive with this key, which matters if the ESP32 is mounted somewhere it could be stolen and its flash read.

```yaml
tesla_ble_vehicle:
  key_role: charging_manager # default: driver
```

Notes:

- The role is fixed when the key is paired. To change it, first remove the existing key in the car (Controls > Locks), then pair again. Pairing again without removing it keeps the key's original role.
- Wake was originally not available to the charging manager role ([teslamotors/vehicle-command#232](https://github.com/teslamotors/vehicle-command/issues/232)). Tested on a 2019 Model 3 with vehicle firmware 2026.44.1: wake works and unlock is rejected. Older vehicle firmware may still reject wake.
- Commands outside the role's permissions (locks, closures, climate, ...) are rejected by the car.

[commits-shield]: https://img.shields.io/github/commit-activity/y/PedroKTFC/esphome-tesla-ble
[commits]: https://github.com/PedroKTFC/esphome-tesla-ble/commits/main
[releases-shield]: https://img.shields.io/github/v/release/PedroKTFC/esphome-tesla-ble
[releases]: https://github.com/PedroKTFC/esphome-tesla-ble/releases
[last-commit-shield]: https://img.shields.io/github/last-commit/PedroKTFC/esphome-tesla-ble
[platform-shield]: https://img.shields.io/badge/platform-Home%20Assistant%20&%20ESPHome-blue




