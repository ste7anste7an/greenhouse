# Heltec T190 greenhouse BLE relay

This PlatformIO project targets the **HT-VMT190-HF** with the onboard SX1262.
It uses the greenhouse relay’s existing BLE scanner, heater settings, maintenance
dashboard and OTA code. The built-in radio uses the same packet format and P2P
settings as the house RAK811 gateway. The carrier is 869.525 MHz with SF7,
125 kHz bandwidth, coding rate 4/5, an eight-symbol preamble and 5 dBm.

## Build and install

Run these commands from the greenhouse repository root.

```sh
pio run -d projects/heltec-t190-ble-relay
pio run -d projects/heltec-t190-ble-relay -t upload --upload-port /dev/cu.usbmodemYOUR_T190
```

Attach the 868 MHz antenna before the radio starts transmitting. The project
uses the native USB serial port at 115200 baud. BOOT on GPIO0 remains the
programming button.

## Buttons and setup

- **Tap the user button (GPIO21)** to show Wi-Fi diagnostics for 12 seconds.
  The display shows the SSID, IP, signal, channel and tunnel status as available.
  The USB serial output also reports the last Wi-Fi disconnect reason.
- **Hold the user button for five seconds** to toggle maintenance Wi-Fi. A
  normal power-up starts with Wi-Fi off. BLE scanning and LoRa continue during
  maintenance. The settings page lists nearby access points if the device
  needs to be moved to another network.
- If the relay has no configured network or cannot join it, use the setup
  network shown on the display and follow the QR prompt. The firmware uses
  the existing local relay Wi-Fi settings as the initial values when present.
- Use `BLE LIST` and `BLE SELECT AA:BB:CC:DD:EE:FF` over USB to select a
  thermometer. A single compatible sensor in range can be followed
  automatically. `LORA CHECK` reinitializes the onboard SX1262.

## Heater transmitter and OTA

The optional 433 MHz heater transmitter uses **GPIO2** for its data signal,
with a shared ground. GPIO2 is also the QuickLink SDA line, so leave QuickLink
I²C free when using it for heater control. The heater codes and thresholds
belong to the relay’s own settings. Configure them on the new relay or send
them from the house gateway.

Local OTA uses two 4 MiB app slots. Online OTA expects a protected catalog at
`https://firmware.ste7an.nl/greenhouse/t190-relay/` with target
`heltec-t190-ble-relay`. Publish T190 releases to that directory before using
online updates. The remote maintenance tunnel uses the local greenhouse relay
configuration. If the T190 and the TTGO share a relay tunnel identity, enable
maintenance Wi-Fi on one at a time.

[Heltec T190 pinout and schematic](https://docs.heltec.org/en/node/esp32/ht_vmt190/index.html)
