# M5Stack Unit C6L greenhouse BLE relay

This firmware targets the **850–960 MHz Unit C6L** with the onboard SX1262 and
64×48 OLED. It uses the same telemetry, acknowledgements and heater messages as
the T190 and RAK811 house gateways. The radio runs at 869.525 MHz with SF7,
125 kHz bandwidth, coding rate 4/5, an eight-symbol preamble and 5 dBm.
Connect the LoRa antenna before powering the relay.
When swapping in the C6L, power down the previous relay so the house gateway
receives a single greenhouse telemetry stream.

## Display and user button

- The top row shows LoRa, Bluetooth, heaters **1** and **2**, and Wi-Fi.
  LoRa bars indicate an acknowledgement and a cross indicates a missed reply.
  The Bluetooth symbol fills in when the selected thermometer is heard.
  A filled heater box indicates the last commanded ON state.
- Temperature and humidity appear below the icons.
- **Tap** to cycle through the overview, the two-line Wi-Fi IP address,
  the LoRa link status and relay ID, and the thermometer’s BLE battery and
  signal strength. The overview title shows the firmware version. The LoRa
  page shows the latest reply’s RSSI and SNR.
- **Hold for five seconds** to toggle maintenance Wi-Fi. The Wi-Fi symbol
  flashes while joining and stays visible once connected or running the setup
  access point. Wi-Fi starts off on a normal power-up. BLE and LoRa
  continue during maintenance.
- From v1.7, maintenance Wi-Fi turns off after 10 minutes without opening
  a maintenance page or successfully submitting a form. This includes time
  spent reconnecting or running the setup hotspot. An open tab's background
  status refreshes leave the timer running. Firmware operations and active
  Wi-Fi scans keep Wi-Fi enabled.
- While an OTA update is running, the overview displays its progress in place
  of temperature and humidity. The readings return when the update ends.

Open the displayed IP in a browser to change Wi-Fi settings or use the heater
controls. From v1.8, **Settings → Bluetooth thermometer** lists nearby
compatible sensors with their Bluetooth address and signal strength. Choose a
sensor and click **Save thermometer** to keep that choice across reboots. Use
**Automatic** for a single compatible thermometer, or **Refresh Bluetooth list**
to see newly detected sensors.

From v1.9, the Xiaomi **MJWSD06MMC** (Smart Temperature and Humidity Monitor 3
Mini) appears by model name in the list. Select its address and enter the
sensor's 32-character **Xiaomi BLE bind key**. The C6L listens for authenticated
temperature, humidity, and battery readings. Allow a few minutes for the first
temperature broadcast.

From v1.10, the C6L remembers up to eight bind keys by Bluetooth address in
NVS. Leave the field blank when switching to a sensor with a saved key. Select
**Automatic** or another thermometer to change the active sensor and keep the
saved keys for later. Thermometers with saved keys stay selectable between
broadcasts. The update imports the selection and key saved on v1.9.

From v1.12, an MJWSD06MMC can also use an authenticated direct Bluetooth
connection. Enter its 24-character Xiaomi **TOKEN** and save. For the first
connection, close the thermometer's live view in Xiaomi Home and tap the
thermometer's button briefly. The Direct Bluetooth status appears in Settings.
The relay listens for broadcasts while the thermometer is unavailable for a
direct connection. Choose **Use broadcasts** to release the direct connection
and keep the saved token for later.

The same form works through the remote relay
when the VPS forwards `/settings/bluetooth`. If the relay cannot join Wi-Fi,
connect to its `Greenhouse-Relay-…` setup network with the key shown on the
Wi-Fi screen and open
`http://192.168.4.1/`. The setup network name is also printed over USB.

## Build and installation

Connect the Unit C6L with a USB data cable. Hold the side reset button for
about three seconds, until the LED changes from green to red, then release it
to enter download mode. Run from the greenhouse repository root.

```sh
pio run -d projects/m5stack-unit-c6l-ble-relay
pio run -d projects/m5stack-unit-c6l-ble-relay -t upload --upload-port /dev/cu.usbmodemYOUR_C6L
```

The build produces `firmware.bin` and `firmware.factory.bin` in
`.pio/build/m5stack-unit-c6l-ble-relay/` under this project. The PlatformIO
upload command handles the first install over USB. With a binary flasher,
write the combined `firmware.factory.bin` at offset `0x0`.
USB serial runs at 115200 baud. `BLE LIST` shows nearby thermometers and
`BLE SELECT AA:BB:CC:DD:EE:FF` saves a selection. The relay can automatically
follow a single compatible sensor. `LORA CHECK` reinitializes the SX1262.
From C6L v1.6, `STATUS` prints the ESP32 reset reason, uptime, current free
heap, and minimum free heap since boot. A missed acknowledgement shows a LoRa
failure and the relay keeps sending on schedule. The firmware resets the radio
when the driver reports an error, and the build bounds the RadioLib BUSY waits
during transmission startup and calibration.

The optional external KaKu 433 MHz transmitter uses **Grove GPIO5** for DATA
and a common ground. The settings and last commanded heater states are stored
on the relay. The boxes on the display reflect relay commands since KaKu
switches do not send confirmation.

## Updates and remote maintenance

The 4 MB partition layout includes two OTA slots of 1,984 KiB each. On the
C6L's LAN address, open **Upload local firmware** from the dashboard or
Settings. Sign in as `admin` with the shared firmware password and select a
C6L app image from [the local firmware folder](../../firmware/c6l-relay/). Online
updates use the protected catalog at
`https://firmware.ste7an.nl/greenhouse/c6l-relay/` with target
`m5stack-unit-c6l-ble-relay`. Publish C6L releases there to use that catalog.

The remote maintenance tunnel uses `include/Esp32RelayTunnel.local.h` when
present. When multiple relays share one tunnel identity, enable maintenance
Wi-Fi on one at a time. The ESP32-C6 build includes Espressif's
[WebSocket Client v1.4.0](https://github.com/espressif/esp-protocols/tree/websocket-v1.4.0/components/esp_websocket_client)
for Arduino ESP32 3.x.

[M5Stack Unit C6L hardware documentation](https://docs.m5stack.com/en/unit/Unit_C6L)
