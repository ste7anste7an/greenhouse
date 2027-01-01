# Greenhouse documentation

Start with the [Greenhouse handover](greenhouse-handover.md) for running versions,
deployment paths, and outstanding checks.

## LoRa gateway installation

[In-house node (T190) en Greenhouse node (C6L) · Nederlandse handleiding (PDF)](installation/handleiding-greenhouse-c6l-t190.pdf)

1. [Greenhouse installation (PNG)](installation/01-greenhouse-installation.png)
2. [House gateway installation (PNG)](installation/02-house-gateway-installation.png)

The [LoRa gateway guide (Word)](installation/Greenhouse%20LoRa%20Gateway%20Guide.docx)
covers wiring, initial configuration, daily use, and OTA updates.

The [LoRa greenhouse technical guide](lora-greenhouse-technical-guide.md) covers
the VPS, tunnel protocol, dashboard refresh, firmware storage, and USB commands.
See [passwords and credentials](lora-greenhouse-technical-guide.md#passwords-and-credentials)
for the VPS files and ESP32 NVS partitions, namespaces, and keys.

## Setup and deployment

- [Board setup, wiring, and firmware](setup.md)
- [VPS tunnel setup](deployment/vps-tunnel.md)
- [Publishing OTA firmware to the VPS](deployment/ota-publishing.md)

## Architecture and hardware projects

- [Firmware implementation](implementation.md)
- [Original greenhouse sensor design](greenhouse-sensor-design.md)
- [Standalone TTGO Wi-Fi sensor](projects/ttgo-wifi-sensor.md)
- [Heltec T190 greenhouse BLE relay](../projects/heltec-t190-ble-relay/README.md)
- [Heltec T190 house Wi-Fi gateway](../projects/heltec-t190-wifi-gateway/README.md)
- [M5Stack Unit C6L greenhouse BLE relay](../projects/m5stack-unit-c6l-ble-relay/README.md)
- [FireBeetle Zigbee serial reader](projects/firebeetle-zigbee-serial.md)
- [RAK811 LoRa range-test setup](projects/rak811-range-test.md)

## Test reports

- [WisNode LoRa range test](reports/lora-range-2026-12-27.md)
- [LoRa walk test](reports/lora-walk-2026-12-27.md)
