# Greenhouse handover

Updated 30 December 2026.

## Running system

| Component | Last verified | Access and operation |
| --- | --- | --- |
| House Wi-Fi/LoRa gateway | Heltec T190 running **v1.5**, confirmed over LAN on 30 December | [LAN Dashboard](http://192.168.1.150/history) · [LAN online updater](http://192.168.1.150/firmware/online) · [Remote Dashboard](https://greenhouse.ste7an.nl/) |
| Greenhouse BLE/LoRa relay | M5Stack Unit C6L running **v1.5**, confirmed after the shared password sync | Hold the user button for five seconds to toggle maintenance Wi-Fi. Tap to cycle to the IP screen. Open the IP on the LAN or use the [remote relay page](https://greenhouse.ste7an.nl/relay/) while its tunnel is connected. |
| VPS | Traefik is reachable on port 443. The dashboard and both firmware listings challenged anonymous requests on 30 December. | SSH to `stefan@pt.ste7an.nl`. The running greenhouse relay stack uses `/home/stefan/projects/greenhouse/docker-compose-traefik.yaml`. Nginx serves the protected firmware hostname. |
| Source | GitHub `main` was verified at `5d369ed`. `bbc310d` contains the gateway changes, including T190 v1.5. | [Greenhouse repository](https://github.com/ste7anste7an/greenhouse) · [Core2 range-test guide](projects/rak811-range-test.md) |

The C6L reads the BLE thermometer and sends reports to the T190 over point-to-point LoRa. The T190 hosts the Dashboard and stores history. The C6L starts with Wi-Fi off after a power cycle, and BLE, LoRa and local heater control continue in that mode.

## Firmware and passwords

- **House gateway.** Its catalog is `/greenhouse/t190-gateway/`. The current release filename is `t190-v1.5.bin`. The deployed relay selects this catalog with `TUNNEL_GATEWAY_TARGET=heltec-t190-wifi-gateway`. [T190 firmware listing](https://firmware.ste7an.nl/greenhouse/t190-gateway/index.html)
- **Greenhouse relay.** Its catalog is `/greenhouse/c6l-relay/`. The restored listing shows the exact filenames `c6l-v1.2.bin` through `c6l-v1.5.bin`. On the relay's updater, enter the download credentials and click **Load firmware list** to load the C6L catalog. [C6L firmware listing](https://firmware.ste7an.nl/greenhouse/c6l-relay/index.html)
- **VPS storage.** The firmware web root for this project is `/home/stefan/projects/esp32/firmware_microblocks_lvgl/greenhouse`. Each board directory contains the app-only binaries, a browser listing at `index.html`, and the OTA manifest at `index.json`. [Firmware layout and OTA procedure](lora-greenhouse-technical-guide.md#3-firmware-files-and-ota)
- **Dashboard login.** Traefik uses `TUNNEL_ADMIN_USER` and the bcrypt hash in `TUNNEL_ADMIN_HASH` from `/home/stefan/projects/greenhouse/.env`.
- **Dashboard and firmware login.** Use `admin` and the shared password on both HTTPS sites. Portainer holds the dashboard hash in `TUNNEL_ADMIN_HASH`. Nginx holds the firmware hash in `/home/stefan/projects/greenhouse/greenhouse.htpasswd`. Older updaters may prefill `greenhouse-update`; enter `admin` in the editable download username field. A successful online update copies the new password into that gateway's local `otaPassword` key. [Password stores and NVS keys](lora-greenhouse-technical-guide.md#passwords-and-credentials)

To rotate the shared password, enable maintenance Wi-Fi on the C6L and run `python3 deploy/firmware/rotate-ota-password.py` from an interactive terminal. The script updates the firmware website and reinstalls each gateway's current release so it adopts the password after reboot. Use `--sync-only` to retry gateway sync with the current firmware website password. [Rotation procedure](lora-greenhouse-technical-guide.md#change-the-shared-firmware-and-ota-password)

## Tunnel issue and verification

The house gateway briefly lost its remote connection when a Dashboard refresh requested the entire history. A newly logged heater event can trigger that refresh. With v1.4, the 42 KB history response took **0.43 seconds** on the LAN and failed with HTTP 502 after **11.2 seconds** through the VPS in the measured request.

The house v1.5 build sends fewer, larger WebSocket messages for these responses. The buffering passed a test with a 42 KB response, and the house gateway now reports v1.5 on the LAN. A live remote history load and a normal heater command with the Dashboard open are still to be verified after the update. The Dashboard can also be viewed through its LAN address during the test.

## Operating notes

- Heater settings and KaKu codes belong to the BLE relay. The house gateway sends changes over LoRa. Each heater action transmits three bursts of three frames with a two-second gap between bursts. The relay restores its last commanded states after a reboot. The indicators show those commands because KaKu sockets provide no state feedback.
- When a remote page is unavailable, check the device's LAN access, Wi-Fi and tunnel status. For the greenhouse relay, also check whether maintenance Wi-Fi is enabled. [Troubleshooting](lora-greenhouse-technical-guide.md#7-troubleshooting)
- The T190 house and relay builds, the C6L relay build, and the Core2 range, GPS and coverage builds passed before the source push. Generated route plots, raw test logs and theme previews are stored locally under `reports/`.

Board setup and recovery instructions are in the [T190 house guide](../projects/heltec-t190-wifi-gateway/README.md), [C6L relay guide](../projects/m5stack-unit-c6l-ble-relay/README.md), and [T190 BLE relay guide](../projects/heltec-t190-ble-relay/README.md). The [LoRa technical guide](lora-greenhouse-technical-guide.md) covers the tunnel protocol, firmware layout, and USB commands.
