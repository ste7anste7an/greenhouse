# LoRa greenhouse technical guide

This guide covers the two TTGO T-Display gateways, their RAK811 WisNodes, and the Traefik VPS deployment. Start with the [illustrated installation sheets](README.md#lora-gateway-installation) for physical placement and the [LoRa gateway guide](installation/Greenhouse%20LoRa%20Gateway%20Guide.docx) for basic operation.

## 1. System overview

| Component | Role | What it stores |
| --- | --- | --- |
| Greenhouse BLE/LoRa relay | Reads the BLE thermometer, sends LoRa reports and probes, and drives the optional KaKu transmitter | Selected thermometer, maintenance Wi-Fi and OTA credentials, heater configuration and last commanded output |
| House Wi-Fi/LoRa gateway | Receives LoRa reports, replies in the relay's receive window, and serves the main dashboard | Wi-Fi and dashboard settings, temperature history, and received heater events |
| VPS tunnel relay | Receives the two outbound WebSockets and forwards supported browser requests | Active device connections and in-flight responses in memory |
| VPS firmware server | Serves the protected application images and catalogs | Two published images and one catalog per gateway |

```mermaid
flowchart LR
    Sensor["BLE thermometer"] -->|BLE advertisements| Greenhouse["Greenhouse TTGO"]
    Greenhouse <-->|"P2P LoRa via two RAK811s"| House["House TTGO"]
    Greenhouse -->|"Outbound WSS in maintenance mode"| Traefik["VPS Traefik"]
    House -->|"Outbound WSS"| Traefik
    Browser["Browser"] -->|"HTTPS and HTTP polling"| Traefik
    Traefik -->|"Dashboard and device routes"| Tunnel["Python tunnel relay"]
    Traefik -->|"Firmware hostname"| Nginx["Nginx firmware server"]
    Nginx --- Files["Firmware directory on VPS"]
    Tunnel ---|"Read-only catalog mount"| Files
```

The house gateway normally stays on the home Wi-Fi. Both units serve their own LAN HTTP pages on port 80. The greenhouse relay starts with Wi-Fi off after a cold boot. Hold **S1** for five seconds to enable or disable maintenance Wi-Fi. BLE scanning, LoRa and local heater evaluation continue in either mode. A flashing Wi-Fi icon shows connection in progress. A green icon and an IP address indicate a station connection. A separate link icon shows the tunnel state. **Turn Wi-Fi off** on the relay dashboard requires the relay's current OTA password.

In **Settings → Scan Wi-Fi networks**, results include SSID, BSSID and RSSI and are sorted strongest first. When several access points serve the saved SSID, the firmware tries the strongest compatible one first. From house v1.15 and relay v1.21, the gateway gives its saved network 30 seconds to connect before showing the setup QR code. With no network configured, setup is available immediately. The built-in setup password is `admin123`. Open the network sign-in prompt or visit `http://192.168.4.1/settings`. The greenhouse relay offers its setup network while maintenance Wi-Fi is enabled.

## 2. VPS deployment

SSH administration uses `stefan@pt.ste7an.nl`. On this deployment, Traefik's `websecure` entrypoint offers the two HTTPS hostnames on port 443. Port 7777 belongs to the standalone Caddy example in the [general tunnel guide](deployment/vps-tunnel.md).

| Public address | Who uses it | Handler |
| --- | --- | --- |
| `https://greenhouse.ste7an.nl/` | Browser and house dashboard API clients | Basic Auth on Traefik, then the house connection in the Python relay |
| `https://greenhouse.ste7an.nl/relay/` | Browser and greenhouse maintenance API clients | Same dashboard login, then the greenhouse connection |
| `wss://greenhouse.ste7an.nl/__tunnel` | House TTGO | House bearer token checked by the Python relay |
| `wss://greenhouse.ste7an.nl/__relay_tunnel` | Greenhouse TTGO | Separate greenhouse bearer token checked by the Python relay |
| `https://firmware.ste7an.nl/greenhouse/` | Browser listings and house OTA download | Nginx firmware authentication |
| `https://firmware.ste7an.nl/greenhouse/relay/` | Browser listings and greenhouse OTA download | Same Nginx firmware authentication, separate catalog |

### Dashboard and device tunnel stack

The [Traefik Compose file](../deploy/tunnel/docker-compose.traefik.yaml) builds the Python service from [`deploy/tunnel`](../deploy/tunnel). From the VPS checkout, run:

```sh
cd deploy/tunnel
docker compose -f docker-compose.traefik.yaml up -d --build
docker compose -f docker-compose.traefik.yaml logs --tail=80 relay
```

Run it under the existing Compose project name when updating a deployment. The container listens on port 8080 inside Docker's existing external `proxy` network. Its Compose file publishes no host ports. The service runs as UID/GID 65534, with a read-only root filesystem, dropped capabilities, and a read-only firmware catalog bind mount.

Traefik sends the two exact device paths to its priority-100 device router. That route passes the bearer header to the relay service. The host-wide dashboard router has priority 10. Its middleware runs browser Basic Auth, strips that Authorization header before proxying, and sets response headers for content sniffing, framing and referrers. The Traefik TLS setup for `websecure` must provide certificates for the deployed hostnames. A site with per-router TLS needs the corresponding TLS labels as described in the [general tunnel guide](deployment/vps-tunnel.md#use-an-existing-traefik-instead-of-caddy).

| Setting in the tunnel stack | Where it is used |
| --- | --- |
| `TUNNEL_DOMAIN=greenhouse.ste7an.nl` | Traefik host rule and the relay's expected browser origin |
| `TUNNEL_PORT=443` | Fixed by the Traefik Compose file for origin handling. The internal service port is 8080. |
| `TUNNEL_ADMIN_USER`, `TUNNEL_ADMIN_HASH` | Traefik browser login. A bcrypt hash belongs in the VPS-side `.env` in single quotes. |
| `TUNNEL_DEVICE_TOKEN` | House device token, 64 lowercase hex characters |
| `TUNNEL_RELAY_TOKEN` | Different 64-character lowercase hex token. Setting this enables the greenhouse socket and routes. |
| `TUNNEL_FIRMWARE_DIRECTORY` | Optional host directory override for the catalog bind mount |

A new device token can be generated with `openssl rand -hex 32`. Put the house URL and its matching token in `include/Esp32Tunnel.local.h`. Use `include/Esp32RelayTunnel.local.h` for the greenhouse URL and token. Both headers use the names `Esp32TunnelUrl` and `Esp32TunnelToken`. The firmware compiles the corresponding header into each image. Without that tunnel header the build has no active remote tunnel. The optional house Wi-Fi defaults are in `include/Esp32Wifi.local.h`. The relay maintenance build takes its initial Wi-Fi defaults from `include/Esp32RelayWifi.local.h`. Saved Wi-Fi settings take precedence. Keep those headers, the VPS `.env`, the heater key, and any builds containing them private.

### Firmware server and Portainer

The firmware service is a separate Nginx container on the same `proxy` network. Traefik routes `firmware.ste7an.nl` to it. Use the [Portainer Compose file](../deploy/firmware/docker-compose.portainer.yaml) for a stack with absolute host bind mounts. The [Nginx configuration](../deploy/firmware/nginx.conf) applies Basic Auth to `/greenhouse/` and its subdirectories. It redirects `/greenhouse` to `/greenhouse/`.

| Portainer template host path | Container path |
| --- | --- |
| `/home/stefan/projects/esp32/firmware_microblocks_lvgl` | `/usr/share/nginx/html` |
| `/home/stefan/projects/esp32/firmware-nginx/nginx.conf` | `/etc/nginx/conf.d/default.conf` |
| `/home/stefan/projects/greenhouse/greenhouse.htpasswd` | `/etc/nginx/greenhouse.htpasswd` |

The template serves the firmware tree read-only. The firmware username is normally `greenhouse-update`. Create the password file with `htpasswd -cB` on first setup. Omit `-c` when updating an existing file so its other entries are preserved. The browser dashboard login and the firmware download login have separate stores. The TTGO sends its device token only to its tunnel endpoint.

## 3. Firmware files and OTA

The published host directory is `/home/stefan/projects/esp32/firmware_microblocks_lvgl/greenhouse`. Both Nginx and the relay read this tree. The relay sees it as `/run/greenhouse/catalog`.

```text
greenhouse/
├── index.html              House browser listing
├── index.json              House OTA catalog
├── v1.14.bin               Previous house build
├── v1.15.bin               House build with 30-second Wi-Fi timeout
└── relay/
    ├── index.html          Greenhouse browser listing
    ├── index.json          Greenhouse OTA catalog
    ├── relay-v1.20.bin     Previous greenhouse build
    └── relay-v1.21.bin     Greenhouse build with 30-second Wi-Fi timeout
```

| Gateway | Catalog `target` | ESP32 application slots |
| --- | --- | --- |
| House | `ttgo-lora-gateway-ota` | `0x10000` and `0x2c0000`, each `0x140000` bytes |
| Greenhouse | `ttgo-lora-relay-ota` | `0x10000` and `0x200000`, each `0x1f0000` bytes |

Each `index.json` uses `schema: 1`. Every release entry has `version`, `file`, `size_bytes`, and `sha256`. `file` is a basename within the catalog's own directory. The dedicated [publisher](../deploy/firmware/publish.py) checks the embedded target and version, slot capacity, and hashes. It publishes app-only `firmware.bin` copies, updates both listings, and prunes the older images after verifying the new releases. Use the [publishing instructions](deployment/ota-publishing.md) for the exact command and dry-run option. Build the house v1.15 image with `ttgo-lora-gateway-ota-v1-15` and relay v1.21 with `ttgo-lora-relay-ota`.

### Online pull and local upload

1. **Online firmware update** loads a dropdown on the remote site using `GET /firmware/online/catalog` for the house or `GET /relay/firmware/online/catalog` for the greenhouse. Python reads the relevant mounted JSON directly and returns version labels and filenames. The list can load through the VPS independently of the TTGO's outbound HTTPS connection to the firmware server.
2. On the greenhouse LAN page, enter the firmware download password and click **Load firmware list**. The browser submits a list job to the TTGO and polls its request ID about every 1.2 seconds. From relay v1.18, a LAN list job or LAN-initiated download pauses the remote tunnel long enough to reuse its TLS memory. It resumes automatically. The house LAN page accepts a typed filename. Open **List available firmware** for the protected server listing.
3. **Download and install** posts the selected file and firmware credentials to the TTGO. The TTGO opens HTTPS directly to Nginx. It expects a 401 challenge when it first requests the catalog without credentials, then fetches the catalog with Basic Auth. It checks the catalog target, selected entry, and binary length. Its worker streams the image in 2 KiB chunks into the inactive slot and compares the SHA-256 with the protected catalog. Certificate and hostname verification apply to the downloads.
4. Only after the download and image checks succeed does the TTGO select the new boot slot and restart. An interrupted or invalid download leaves the existing boot selection in place. If the bootloader starts the new app in pending-verification state, the application confirms it after the startup checks or requests rollback when those checks fail and a previous bootable image exists. House startup confirmation checks settings and history. Greenhouse confirmation checks its maintenance storage and task. Wi-Fi, BLE and LoRa operation can be checked separately after the new version comes up.
5. The status route reports phase, percentage, message and version. The browser polls it every second and the TTGO display shows progress. Expect a brief loss of contact during reboot. The greenhouse relay resumes maintenance Wi-Fi for the OTA restart so its new version can be checked. On successful online boot, the download password becomes the board's local OTA password. The local OTA username is `admin`. The greenhouse **Turn Wi-Fi off** action uses that same board password.

The separate `/firmware` page uploads a local app-only binary on home Wi-Fi using multipart HTTP. It requires the device's OTA login and the upload header set by its own web form. The VPS allowlist exposes the online pull routes. USB is used for the initial OTA partition layout or recovery. A normal app-only update preserves settings and the house LittleFS history. The [house partition table](../partitions/ttgo-lora-gateway-ota.csv) separates `ghsettings`, `ghhistory`, and OTA metadata from the app slots. The [relay table](../partitions/ttgo-lora-relay-ota.csv) separates its NVS and OTA metadata from the app slots.

## 4. Tunnel protocol and browser updates

### Device WebSocket protocol

The ESP32 waits for station Wi-Fi and a plausible clock before opening a TLS WebSocket. The firmware's default trust anchor is Let's Encrypt ISRG Root X1. The upgrade request carries `Authorization: Bearer <device-token>`. Python checks the expected header and keeps one active socket per role, replacing an earlier socket for the same role when a new one connects. Public TLS terminates at Traefik. The private Docker hop forwards the upgraded connection to the relay.

```mermaid
sequenceDiagram
    participant B as Browser
    participant P as VPS relay behind Traefik
    participant T as TTGO tunnel task
    participant H as TTGO HTTP server
    T->>P: Outbound WSS with device bearer
    B->>P: GET /relay/api/status with dashboard login
    P->>T: Binary message containing GET /api/status HTTP/1.1
    T->>H: TCP to the TTGO's own station IP, port 80
    H-->>T: HTTP response with JSON
    T-->>P: Binary response chunks, then text end
    P-->>B: HTTP status, selected headers and JSON body
```

- The VPS maps `/relay/...` to the greenhouse connection and removes the prefix from the device route. It forwards only the explicit paths in [`relay.py`](../deploy/tunnel/relay.py). It rebuilds the request with `Host: greenhouse`, `Connection: close` and, for POST, a Content-Type and Content-Length. The forwarding code uses the request path without the browser query string and translates allowed HEAD requests to GET for the device. Browser Authorization and other arbitrary headers stay at the VPS.
- Each request is one binary WebSocket message carrying raw HTTP with CRLF delimiters. Its total limit is 4,096 bytes. POST forwarding accepts URL-encoded forms and rejects an Origin header that differs from the configured HTTPS origin. Sensitive device forms also check their own CSRF token. Normal local browser requests reach the same HTTP handlers directly.
- The ESP32 reassembles received bytes before opening a local TCP connection. It returns the raw HTTP response in binary chunks of up to 1,024 bytes. When its HTTP connection closes, it sends a WebSocket text message with exactly `end`. Python accumulates at most 256 KiB and parses the HTTP response, including chunked transfer encoding. It returns the final HTTP status and body, carries `Content-Type` and `X-CSRF-Token`, sets `Cache-Control: no-store`, and accepts only known redirect targets. For a greenhouse response it puts `/relay` back on such redirects.
- Each role has a separate lock and serves one in-flight request. The VPS waits up to 12 seconds to get the lock and 15 seconds for a device response. The TTGO has a 2-second local TCP connect timeout and a 10-second response read window. Closing an incomplete exchange prevents a late response from being matched to a later request. The ESP uses a 20-second ping interval and a 15-second pong timeout. Python has a 30-second heartbeat. After disconnects the ESP retries from 2 seconds, backing off to at most 60 seconds. Its initial connection wait is 15 seconds.

See [the ESP32 tunnel task](../src/gateway/RemoteTunnel.cpp) and [the VPS protocol implementation](../deploy/tunnel/relay.py) for framing, buffering, and route handling.

### What refreshes in the browser

The browser uses regular HTTP requests. When used remotely, the VPS carries those requests over the persistent **TTGO-to-VPS** WebSocket. On the LAN they go straight to the TTGO's HTTP server.

| Page | Refresh and data source |
| --- | --- |
| House dashboard at `/` or `/history` | Loads `/api/history` first. Polls `/api/status` two seconds after each completed refresh. Refetches history when the version or clock-ready flag changes. The history version contains the gateway boot session and history revision. |
| House **LoRa link** at `/lora` | The HTML page reloads every 10 seconds. It shows the two radio directions, report/probe counters, and the latest reported relay diagnostics. |
| Greenhouse dashboard at `/relay/` | Polls `/relay/api/status` every two seconds. With LAN access the route is simply `/api/status`. The JSON includes temperature, humidity, LoRa reply counters, IP, tunnel state and firmware version. |
| Heater controls | Poll `heater/status` about every 1.25 seconds while a submitted job is pending. |
| Online OTA | Polls the page's `/status` child route every second. A relay LAN catalog request uses its own short-lived polling job. |
| Wi-Fi scan | Starts by POST, then checks the result with GET about every 600 ms while the scan is in progress. |

The browser updates the current readings in place and redraws the table and graph when needed. The house dashboard uses JavaScript in [`Pages.cpp`](../src/gateway/Pages.cpp). The greenhouse dashboard uses [`RelayMaintenance.cpp`](../src/lora-relay/RelayMaintenance.cpp). History stays on the house gateway.

### Remote route boundaries

| Gateway | Forwarded reads | Forwarded writes |
| --- | --- | --- |
| House | `/`, `/history`, `/settings`, `/api/status`, `/api/history`, `/api/wifi/scan`, `/lora`, `/heaters`, `/heater/status`, `/firmware/online`, `/firmware/online/status` | Online firmware, Wi-Fi settings and scanning, history clear, supported Bluetooth and alert/sampling forms, and heater configuration and sends |
| Greenhouse | `/`, `/api/status`, `/settings`, `/api/wifi/scan`, `/heater/status`, `/firmware/online`, `/firmware/online/status` under `/relay` | Online firmware, Wi-Fi settings and scanning, Wi-Fi off, and heater configuration and sends under `/relay` |

The two catalog routes are served by Python. The `/relay` redirect adds a trailing slash so browser-relative links stay under that prefix. After adding or changing a forwarded route, rebuild the deployed relay container as well as updating any affected firmware. A current LAN handler can otherwise work while the remote path returns 404.

## 5. LoRa, logging and heater control

Wire both radios with ESP32 GPIO32 RX to WisNode TXD, GPIO33 TX to WisNode RXD, and common ground. Attach both antennas, remove the WisNode USB-UART routing jumpers for ESP32 operation, and leave the 5 V pins disconnected between the boards. Power the units over USB. Use the WisNode's module-side P5 connections and 3.3 V UART logic. The WisNodes must be in P2P mode. For a replacement radio, set `at+set_config=lora:work_mode:1` from its own USB UART and restart it.

The ESP32 radio driver uses UART2 at 115200 baud, 8N1. It sends `at+set_config=lorap2p:869525000:7:0:1:8:5` for 869.525 MHz, SF7, 125 kHz bandwidth, coding rate 4/5, eight-symbol preamble, and 5 dBm output. It switches receive and transmit with `transfer_mode:1` and `transfer_mode:2` and sends hexadecimal payloads with `at+send=lorap2p:<hex>`. The UART parser accepts `at+recv=<rssi>,<snr>,<length>:<hex>` reports and limits payloads to 48 bytes.

### Telemetry and acknowledgements

| Packet | Size | Purpose |
| --- | --- | --- |
| `GHR1` | 43 bytes | Temperature report with node and boot session, sequence, relay uptime/free heap, send and acknowledgement counts, BLE age, temperature, humidity, battery, BLE RSSI, and last downlink RSSI/SNR |
| `GHA1` | 16 bytes | Report acknowledgement echoing node, session and sequence |
| `GHP1` | 16 bytes | Probe used to check the link between reports |
| `GHK1` | 16 bytes | Matching probe acknowledgement |
| Heater status, command, or event | 48 bytes | Authenticated heater exchange in a probe reply slot |

The regular report and acknowledgement structs are packed little-endian. Temperature and humidity are in hundredths on the wire. Regular telemetry and its acknowledgements are plaintext. The greenhouse relay sends a sensor report every 30 seconds and normally probes every 10 seconds between reports. A report takes precedence over a probe. The house gateway usually listens, waits about 500 ms after receipt, and replies in that packet's window. The greenhouse relay waits about 150 ms after sending before switching the WisNode to receive and checks for a matching reply within the exchange's roughly 2.2-second window. A timeout can trigger radio reconfiguration. See [the wire structs and timing constants](../include/GreenhouseLora.h) and [the radio command parser](../src/shared/GreenhouseLora.cpp).

The house gateway rejects duplicate or out-of-order sequences for the active relay session. A new relay boot session resets its link counters. House **Link online** expires after 30 seconds without packets once probes have been seen, or 90 seconds in report-only operation. A display can show a healthy LoRa link with stale temperature. Reports expire independently after 90 seconds, and a BLE temperature sample expires after five minutes. House history logging defaults to 30 seconds and only logs an eligible measurement when a report arrives. Increasing the house logging interval reduces history entries. It leaves the LoRa packet schedule unchanged.

For diagnosis, compare **Gateway replies accepted by radio** with **Replies confirmed by relay**. The first counts successful local UART send responses. The second counts acknowledgements the greenhouse ESP32 actually received. Uplink RSSI/SNR is measured on the house radio. Downlink figures shown in the house dashboard were measured on the greenhouse radio and included in a subsequent report.

### Optional heater control

The greenhouse relay owns the four KaKu action slots and saves them in NVS. Each of the two thresholds can map a falling and a rising crossing to an action. A fresh BLE temperature is evaluated locally at the configured interval, **five minutes** by default. Local heater sensing and transmission continue with Wi-Fi off.

The house queues a settings change or a manual action and sends it only in a reply slot opened by a heater probe from the greenhouse relay. This keeps both WisNodes from initiating transmissions independently. Both firmware images need the same dedicated 16-byte `HeaterLoraKey` in the ignored `include/HeaterLora.local.h`. The heater protocol uses AES-CCM with a protected payload and authenticated header. Packet session, slot, ID and configuration revision track the current exchange and prevent outdated settings from being applied. The greenhouse relay reports the result back during a later probe. It queues heater events for the house to log. The house acknowledges events through the same exchange. After a full relay erasure, provision a new shared heater key in both images before using remote heater control again.

The physical KaKu transmitter uses GPIO27. Each action sends three bursts of three frames, with two seconds between bursts. The house history can show Heater 1 or 2 ON/OFF events with the event's available temperature, humidity and signal readings. **Sent** and the fan icons describe the last transmitted command. The KaKu outlets do not return their physical switch state to the relay.

## 6. USB serial commands

Both TTGOs use 115200 baud on USB. Set the terminal to CR, LF or CR/LF and use the exact uppercase spellings below. This USB terminal is separate from UART2 to the RAK811. A USB serial monitor or its adapter can reset the TTGO on open. The greenhouse relay may then need another five-second S1 hold to restore maintenance Wi-Fi.

| Device | Command | Result |
| --- | --- | --- |
| Greenhouse TTGO | `BLE LIST` | Lists detected BLE thermometer addresses, RSSI and an encrypted-advertisement marker if applicable. Automatic selection waits for a single supported, fresh thermometer. |
| Greenhouse TTGO | `BLE SELECT AA:BB:CC:DD:EE:FF` | Saves that thermometer address to NVS and starts following it. This selection survives ordinary restarts and app-only updates. |
| Greenhouse TTGO | `LORA AT` | Queues an `at+version` check on UART2 when the radio is idle. A version reply verifies the TTGO-to-WisNode serial connection. |
| Both OTA TTGOs | `OTA PASSWORD` | Generates, saves, and prints a new local OTA password for `admin`. It also changes the password required by the greenhouse Wi-Fi-off form. The Nginx firmware password file stays separate. |
| House TTGO | `STATUS` | Prints the shared radio pairing flag and saved sample interval. The pairing flag is legacy and does not indicate LoRa link health. |
| House TTGO | `INTERVAL <seconds>` | Saves the house history sampling interval, 10–3,600 seconds. The LoRa report rate and heater evaluation interval are independent. |
| Relay loopback test build | `LORA LOOPBACK` | Checks the exact echo of a test string on UART2. Available in `ttgo-lora-relay-loopback` for a disconnected-radio GPIO32-to-GPIO33 loopback setup. |

The house also shares a parser for `CODE`, `PASSWORD`, `PAIR`, `APKEY`, `APSETUP`, and `SETUP` from the ESP-NOW builds. Use the house web **Settings** for Wi-Fi and the **Heaters** page for LoRa heater control. Those legacy USB verbs do not configure the WisNode P2P link. The [relay CLI](../src/lora-relay/main.cpp), [shared serial parser](../src/shared/RadioSettings.cpp), and [OTA password handler](../src/gateway/FirmwareUpdate.cpp) define the exact behavior.

## 7. Troubleshooting

| Symptom | Check |
| --- | --- |
| LAN works, remote requests return 503 | Confirm the board's station Wi-Fi, clock and tunnel icon. Look for `Remote tunnel connected` over USB and verify the corresponding bearer token and Traefik device route. The greenhouse relay must have maintenance Wi-Fi enabled. |
| Remote route returns 404 while the LAN page works | Check the deployment's `relay.py` allowlist, the `/relay/` prefix, and whether `TUNNEL_RELAY_TOKEN` enables that role. Rebuild the stack if the server still uses an old relay image. |
| POST says to open the configured HTTPS hostname | Access the dashboard on the hostname configured by `TUNNEL_DOMAIN` and port. The origin comparison includes the port for non-443 deployments. |
| Firmware URL returns 401 | This is expected without the firmware username and password. If it persists with credentials, check the Nginx password file mount and realm. |
| Firmware URL returns 403 even with credentials | Check the Nginx mount and read permissions on the host image and its parent directories. Inspect the firmware container logs. |
| The remote list is empty or has old versions | Check `index.json` and its target under the mounted catalog directory. The catalog bind mount must match the directory Nginx serves. |
| Relay LAN firmware list cannot connect over HTTPS | Check its time and TLS messages in USB logs. Relay v1.18 and later reuse the tunnel buffers during LAN-initiated firmware requests. A brief remote disconnect is expected. |
| LoRa reports arrive but the display shows missing replies | Use `LORA AT` to verify the UART, check antennas and TX/RX jumpers, and compare the house radio reply count with the relay's confirmed count. |
| LoRa is online but there is no temperature history | Confirm the selected BLE thermometer, sample freshness, and the house history status. Probe traffic alone cannot create a temperature sample. |

Use the [deployment files](../deploy), [LoRa and KaKu source](../src/lora-relay), and [LoRa test reports](README.md#test-reports) when diagnosing a deployed system.
