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
- While an OTA update is running, the overview displays its progress in place
  of temperature and humidity. The readings return when the update ends.

Open the displayed IP in a browser to select a thermometer, change Wi-Fi
settings or use the heater controls. If the relay cannot join Wi-Fi, connect to
its `Greenhouse-Relay-…` setup network with `admin123` and open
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

The optional external KaKu 433 MHz transmitter uses **Grove GPIO5** for DATA
and a common ground. The settings and last commanded heater states are stored
on the relay. The boxes on the display reflect relay commands since KaKu
switches do not send confirmation.

## Updates and remote maintenance

The 4 MB partition layout includes two OTA slots of 1,984 KiB each. Use the
local firmware update page to upload this project's `firmware.bin`. Online
updates use the protected catalog at
`https://firmware.ste7an.nl/greenhouse/c6l-relay/` with target
`m5stack-unit-c6l-ble-relay`. Publish C6L releases there to use that catalog.

The remote maintenance tunnel uses `include/Esp32RelayTunnel.local.h` when
present. When multiple relays share one tunnel identity, enable maintenance
Wi-Fi on one at a time. The ESP32-C6 build includes Espressif's
[WebSocket Client v1.4.0](https://github.com/espressif/esp-protocols/tree/websocket-v1.4.0/components/esp_websocket_client)
for Arduino ESP32 3.x.

[M5Stack Unit C6L hardware documentation](https://docs.m5stack.com/en/unit/Unit_C6L)
