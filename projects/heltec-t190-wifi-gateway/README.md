# Heltec T190 house Wi-Fi gateway

The **HT-VMT190-HF** uses its onboard SX1262 to receive the greenhouse BLE
relay’s LoRa packets. It acknowledges reports and link probes using the
existing greenhouse protocol. It runs the house dashboard, link and heater
pages, and LittleFS history. Its display shows the LAN IP, clock, latest
reading, LoRa status and tunnel status. A five-segment **BLE** battery shows
the thermometer’s charge. The **H1** and **H2** fans spin green when the
relay reports ON and stay still when it reports OFF. A question mark
indicates an unknown state.

Attach an 868 MHz antenna. The gateway and relay use 869.525 MHz, SF7, 125 kHz
bandwidth, coding rate 4/5, an eight-symbol preamble and 5 dBm.

## Build and upload

From the greenhouse repository root, select the USB port for the house unit:

```sh
pio run -d projects/heltec-t190-wifi-gateway
pio run -d projects/heltec-t190-wifi-gateway -t upload --upload-port /dev/cu.usbmodemYOUR_HOUSE_T190
```

On first boot the project uses the existing local greenhouse network profile
from `include/Esp32RelayWifi.local.h` when present. Its setup Wi-Fi and QR
appear if it needs network configuration. Open the LAN address on the display
to view readings or change the saved Wi-Fi settings.

The remote dashboard uses the existing house tunnel configuration. When
replacing a TTGO with the same tunnel identity, power down the old house
gateway before keeping the new one online.

Local OTA uses two 4 MiB app slots. Online OTA expects a protected catalog at
`https://firmware.ste7an.nl/greenhouse/t190-gateway/` with target
`heltec-t190-wifi-gateway`. Set `TUNNEL_GATEWAY_TARGET=heltec-t190-wifi-gateway`
in the Traefik relay stack's environment so its online updater serves this
catalog.

Use `/firmware/online` for the first update. Enter the firmware download
credentials and select a T190 release. After the new firmware boots successfully,
`/firmware` on the LAN accepts the same password with the username `admin`.
