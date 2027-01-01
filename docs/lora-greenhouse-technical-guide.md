# LoRa greenhouse technical guide

This guide covers the greenhouse LoRa link, the web dashboards, and the Traefik VPS deployment. The house runs a Heltec T190 Wi-Fi gateway. The greenhouse can use a Heltec T190 BLE relay or an M5Stack Unit C6L BLE relay. See the [illustrated installation sheets](README.md#lora-gateway-installation) for placement and the board guides for setup and USB installation.

## 1. System overview

| Component | Role | What it stores |
| --- | --- | --- |
| Greenhouse BLE/LoRa relay | Reads the BLE thermometer, sends LoRa reports and probes, and drives the optional KaKu transmitter | Selected thermometer, maintenance Wi-Fi and OTA credentials, heater configuration and last commanded output |
| House Wi-Fi/LoRa gateway | Receives LoRa reports, replies in the relay's receive window, and serves the main dashboard | Wi-Fi and dashboard settings, temperature history, and received heater events |
| VPS tunnel relay | Receives the two outbound WebSockets and forwards supported browser requests | Active device connections and in-flight responses in memory |
| VPS firmware server | Serves the protected application images and catalogs | Published images and one catalog per firmware target |

| Role | Board guide | Controls and display |
| --- | --- | --- |
| House gateway | [Heltec T190 house Wi-Fi gateway](../projects/heltec-t190-wifi-gateway/README.md) | The TFT shows the LAN IP, LoRa and tunnel status, readings, BLE battery, and heater indicators. |
| Greenhouse relay | [Heltec T190 BLE relay](../projects/heltec-t190-ble-relay/README.md) | Tap the user button on GPIO21 for Wi-Fi diagnostics. The TFT shows the IP when connected and a QR code in setup mode. |
| Greenhouse relay | [M5Stack Unit C6L BLE relay](../projects/m5stack-unit-c6l-ble-relay/README.md) | Tap the user button to cycle through the overview, Wi-Fi IP, LoRa, and BLE pages on the OLED. The Wi-Fi IP page shows the address on two lines. |

```mermaid
flowchart LR
    Sensor["BLE thermometer"] -->|BLE advertisements| Greenhouse["Greenhouse BLE relay"]
    Greenhouse <-->|"Point-to-point LoRa"| House["House Wi-Fi gateway"]
    Greenhouse -->|"Outbound WSS in maintenance mode"| Traefik["VPS Traefik"]
    House -->|"Outbound WSS"| Traefik
    Browser["Browser"] -->|"HTTPS and HTTP polling"| Traefik
    Traefik -->|"Dashboard and device routes"| Tunnel["Python tunnel relay"]
    Traefik -->|"Firmware hostname"| Nginx["Nginx firmware server"]
    Nginx --- Files["Firmware directory on VPS"]
    Tunnel ---|"Read-only catalog mount"| Files
```

The house gateway normally stays on the home Wi-Fi. Both gateways serve their own LAN HTTP pages on port 80. The greenhouse relay starts with Wi-Fi off after a cold boot. Hold the relay's **user button** for five seconds to toggle maintenance Wi-Fi. BLE scanning, LoRa and local heater evaluation continue in either mode. The **Turn Wi-Fi off** action on the relay dashboard uses the relay's current OTA password.

In **Settings → Scan Wi-Fi networks**, results include SSID, BSSID and RSSI and are sorted strongest first. When several access points serve the saved SSID, the firmware tries the strongest compatible one first. The gateway gives its saved network 30 seconds to connect before starting the setup hotspot. With no network configured, setup is available immediately. The relay offers its setup network while maintenance Wi-Fi is enabled.

On the T190, scan the setup QR code. On the C6L, join the `Greenhouse-Relay-…` network shown in the USB log and read the setup key on the Wi-Fi screen. Join the two displayed key lines without spaces. Open the network sign-in prompt or visit `http://192.168.4.1/settings`.

## 2. VPS deployment

SSH administration uses `stefan@pt.ste7an.nl`. On this deployment, Traefik's `websecure` entrypoint offers the two HTTPS hostnames on port 443. Port 7777 belongs to the standalone Caddy example in the [general tunnel guide](deployment/vps-tunnel.md).

| Public address | Who uses it | Handler |
| --- | --- | --- |
| `https://greenhouse.ste7an.nl/` | Browser and house dashboard API clients | Basic Auth on Traefik, then the house connection in the Python relay |
| `https://greenhouse.ste7an.nl/relay/` | Browser and greenhouse maintenance API clients | Same dashboard login, then the greenhouse connection |
| `wss://greenhouse.ste7an.nl/__tunnel` | House gateway | House bearer token checked by the Python relay |
| `wss://greenhouse.ste7an.nl/__relay_tunnel` | Greenhouse relay | Separate greenhouse bearer token checked by the Python relay |
| `https://firmware.ste7an.nl/greenhouse/` and its board subdirectories | Browser listings and OTA downloads | Nginx firmware authentication |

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
| `TUNNEL_ADMIN_USER`, `TUNNEL_ADMIN_HASH` | Traefik browser login. See [passwords and credentials](#passwords-and-credentials) for the deployed file path and storage format. |
| `TUNNEL_DEVICE_TOKEN` | House device token, 64 lowercase hex characters |
| `TUNNEL_RELAY_TOKEN` | Different 64-character lowercase hex token. Setting this enables the greenhouse socket and routes. |
| `TUNNEL_GATEWAY_TARGET=heltec-t190-wifi-gateway` | Selects the T190 house catalog for the remote updater |
| `TUNNEL_FIRMWARE_DIRECTORY` | Optional host directory override for the catalog bind mount |

Put the house URL and its matching token in `include/Esp32Tunnel.local.h`. Use `include/Esp32RelayTunnel.local.h` for the greenhouse URL and token. Both headers use the names `Esp32TunnelUrl` and `Esp32TunnelToken`. A build needs the corresponding header to open its tunnel. See [how credentials are created](#how-credentials-are-created) for token generation.

### Firmware server and Portainer

The firmware service is a separate Nginx container on the same `proxy` network. Traefik routes `firmware.ste7an.nl` to it. Use the [Portainer Compose file](../deploy/firmware/docker-compose.portainer.yaml) for a stack with absolute host bind mounts. The [Nginx configuration](../deploy/firmware/nginx.conf) applies Basic Auth to `/greenhouse/` and its subdirectories. It redirects `/greenhouse` to `/greenhouse/`.

| Portainer template host path | Container path |
| --- | --- |
| `/home/stefan/projects/esp32/firmware_microblocks_lvgl` | `/usr/share/nginx/html` |
| `/home/stefan/projects/esp32/firmware-nginx/nginx.conf` | `/etc/nginx/conf.d/default.conf` |
| `/home/stefan/projects/greenhouse/greenhouse.htpasswd` | `/etc/nginx/greenhouse.htpasswd` |

The template serves the firmware tree read-only.

### Passwords and credentials

| Where the password is used | Account or network | Exact storage location and type |
| --- | --- | --- |
| Remote house dashboard and greenhouse relay at `https://greenhouse.ste7an.nl/` and `/relay/` | `admin` via `TUNNEL_ADMIN_USER` | In Portainer, the `greenhouse` stack's **Environment variables** hold `TUNNEL_ADMIN_USER` and the bcrypt value `TUNNEL_ADMIN_HASH`. The stack passes them to Traefik's Basic Auth middleware through a Docker label. For a CLI deployment, set the same values in the Compose `.env` and single-quote the hash to preserve its dollar signs. |
| Firmware downloads and file listings under `https://firmware.ste7an.nl/greenhouse/` | `admin` | VPS file `/home/stefan/projects/greenhouse/greenhouse.htpasswd`, mounted read-only at `/etc/nginx/greenhouse.htpasswd`. The account line has the form `admin:bcrypt-hash` when maintained with `htpasswd -B`. Nginx checks it with HTTP Basic Auth over HTTPS. |
| Local firmware upload at `/firmware` on home Wi-Fi | `admin` | Each board keeps its own NVS string under `otaPassword`. On the house gateway it is in partition `ghsettings`, namespace `greenhouse`. On the BLE relay it is in partition `nvs`, namespace `relay-maint`. The stored value is the password itself. The upload page uses HTTP Digest authentication. The relay's **Turn Wi-Fi off** form checks the same saved string. |
| Home Wi-Fi, including the relay's maintenance connection | Wi-Fi SSID | The house stores the password in the `wifiPassword` field of the `config` blob in `ghsettings` / `greenhouse`. The relay stores it in the `password` field of the `wifiConfig` blob in `nvs` / `relay-maint`. Both fields hold the password string. |
| LAN dashboard and online updater opened over the LAN | `admin` | Uses the device's saved `otaPassword`. A device without a saved OTA password uses its setup key. The remote dashboard uses the Traefik login. |
| Temporary setup hotspot | Setup SSID shown by the gateway | The gateway generates a 16-character hexadecimal WPA2 passphrase on first use and saves it in `setupApKey` in the same NVS namespace as `otaPassword`. The T190 includes it in the QR code. The C6L shows it on the Wi-Fi screen. The hotspot allows Wi-Fi configuration and scans. |

The optional build-time Wi-Fi defaults are the `Esp32WifiSsid` and `Esp32WifiPassword` strings in the Git-ignored `include/Esp32RelayWifi.local.h`. A build that uses those defaults can carry them in its app-only `.bin`. Saved Wi-Fi settings take precedence when present.

The device tunnel uses bearer tokens. The VPS stores the raw 64-character lowercase hex strings as `TUNNEL_DEVICE_TOKEN` and `TUNNEL_RELAY_TOKEN` in `/home/stefan/projects/greenhouse/.env`. Each board compiles its own token from `Esp32TunnelToken` in the corresponding local header. The optional LoRa heater control uses the same raw 16-byte `HeaterLoraKey` in `include/HeaterLora.local.h` on both builds. Keep the headers, VPS `.env`, and any builds containing these values private. VPS SSH sign-in uses the separate host account `stefan`.

#### How credentials are created

- **Remote dashboard.** Use `openssl rand -hex 16` to generate a 32-character password. Run `htpasswd -nB -C 12 admin` and enter that password at the prompt. The command prints an `admin:hash` record. Put `admin` in `TUNNEL_ADMIN_USER` and the part after the colon in `TUNNEL_ADMIN_HASH`. Bcrypt generates a fresh salt each time, so separate hashes can verify the same password. For browser sign-in, use the generated hex string as the password. [Apache `htpasswd` manual](https://httpd.apache.org/docs/2.4/programs/htpasswd.html)
- **Firmware downloads.** On the VPS, `htpasswd -B -C 12 /home/stefan/projects/greenhouse/greenhouse.htpasswd admin` prompts for the same password and updates the account's bcrypt entry. Add `-c` only when creating the file for the first time, because it replaces any existing file. Enter `admin` in the online updater's **Download username** field. Older firmware may still prefill `greenhouse-update`, and the field is editable. [Apache `htpasswd` manual](https://httpd.apache.org/docs/2.4/programs/htpasswd.html)
- **Local OTA.** A successful online update copies the password you entered for the firmware server to the board's `otaPassword`. To generate an independent local password, run `OTA PASSWORD` over USB. The ESP32 fills 16 bytes using `esp_fill_random()`, encodes them as 32 lowercase hex characters, saves the string as `otaPassword`, and prints it on USB. A later successful online update replaces that local password with the download password. [OTA password implementation](../src/gateway/FirmwareUpdate.cpp)
- **Wi-Fi.** The home or maintenance SSID and password come from the network you configure in **Settings** or in the optional local header. The setup hotspot uses a fixed passphrase from the source code. Its default SSID includes six hex digits from the board's MAC address, so each unit can advertise a different setup name. The T190's QR code encodes the hotspot's SSID and passphrase. [Setup Wi-Fi code](../src/shared/SetupWifi.cpp)
- **Tunnel and heater control.** Run `openssl rand -hex 32` separately for the house and BLE relay to generate two 64-character bearer tokens. For the optional heater key, `openssl rand -hex 16` produces 32 hex characters. Convert each pair of characters to one byte for the 16-element `HeaterLoraKey` array used in both builds.

#### ESP32 NVS partitions, namespaces, and keys

NVS is the ESP32's persistent key-value store. A **partition** is a named region of flash. A **namespace** groups entries within a partition. A **key** is the name of a typed entry within that namespace. The full address is **partition / namespace / key**, so `ghsettings / greenhouse / otaPassword` and `nvs / relay-maint / otaPassword` refer to separate entries. For example, `preferences.begin("greenhouse", false, "ghsettings")` opens the `greenhouse` namespace in `ghsettings` for reading and writing. A two-argument call such as `otaSettings.begin("relay-maint", false)` uses the default `nvs` partition.

| Board and partition | Namespace | Entries |
| --- | --- | --- |
| T190 house `ghsettings` at `0x810000` | `greenhouse` | `config` is the main settings blob, including home Wi-Fi. `otaPassword` is the active OTA login string. `otaNextLogin` is the pending OTA login blob. |
| House `ghsettings` | `ghradio` | Shared radio settings, including the `interval` sampling setting and the `setupQr` setup profile record. The LoRa house hotspot uses the built-in passphrase shown above. |
| BLE relay `nvs` at `0x9000` on T190 and C6L | `relay-maint` | `wifiConfig` is the maintenance Wi-Fi blob. `otaPassword` is the active OTA login string. `otaNextLogin` is the pending OTA login blob. |
| BLE relay `nvs` | `lora-relay` | `ble` stores the selected thermometer's six-byte Bluetooth address and, on C6L v1.9, its optional 16-byte bind key. C6L v1.10 reads this older record and saves new selections in `bleConfig`, a blob containing the active address and up to eight address/bind-key pairs. |
| C6L relay `nvs` | `lora-relay` | From v1.12, `bleDirect` stores the active address, saved bind keys, and an optional 12-byte Xiaomi device token and direct-mode setting for each saved sensor. It imports the earlier `bleConfig` record. The token authenticates a direct MJWSD06MMC connection, and the bind key authenticates broadcasts. |
| BLE relay `nvs` | `relay-heaters` | `config-v2` holds heater codes and thresholds. `last-output` is a byte containing the last commanded states and which states are known. `lora-session` stores the heater link session counter. |

The firmware accesses strings through `putString()` and `getString()`. It uses `putBytes()` and `getBytes()` for a **blob**, which is a byte-for-byte copy of a record. For example, the relay's `wifiConfig` entry contains both the SSID and password fields. There is no separate NVS key for each field inside that blob. The temporary `otaNextLogin` blob holds a password and the address of the intended OTA slot. On boot the firmware checks that address before copying the password to `otaPassword` and clearing the temporary entry. If a different slot boots, the staged password is discarded.

Namespaces organize settings. Encryption is configured separately. These builds save the password strings and blob fields in ordinary NVS. A normal app-only OTA update writes an app slot and preserves the NVS partitions. See [house settings initialization](../src/gateway/main.cpp), [relay settings initialization](../src/lora-relay/RelayMaintenance.cpp), and [OTA password handling](../src/gateway/FirmwareUpdate.cpp).

#### How NVS values are created

The partition name and hex address come from the board's partition CSV. For example, `0x810000` is the byte offset where the house T190's `ghsettings` partition starts in flash. The namespace and key names are chosen in the source code. The table shows how the data stored under those names is produced. [T190 house partition table](../projects/heltec-t190-wifi-gateway/partitions.csv) · [C6L relay partition table](../projects/m5stack-unit-c6l-ble-relay/partitions.csv)

| NVS key | Stored value and how it is produced |
| --- | --- |
| House `config` and relay `wifiConfig` | Saving **Wi-Fi settings** stores the selected SSID and entered password as strings inside the blob. The house blob also holds alert and notification settings. A blank password field keeps the saved password when saving the same protected SSID. Choosing **Open network** clears the password. |
| `otaPassword` | A string copied from a successful online update or generated by `OTA PASSWORD`. Before either operation, a fresh board has no saved local OTA password. |
| `otaNextLogin` | A temporary blob written after the downloaded image passes verification. It contains the password submitted to the updater and the flash address of the OTA slot containing that image. The address comes from the partition selected by the ESP32's OTA API. On boot the app uses the address to decide whether to promote the password to `otaPassword`. |
| House `interval` and `setupQr` | `interval` is a 16-bit count of seconds saved from the sampling settings or the USB `INTERVAL` command. The LoRa default is 30 seconds. When the house builds a default `setupQr` record, it saves the MAC-derived installation name and the built-in setup passphrase. |
| Relay `ble` | Six bytes copied from the address supplied to `BLE SELECT`. `BLE LIST` displays nearby addresses. If the relay automatically picks the only eligible thermometer, that choice is kept in memory until reboot unless explicitly saved. |
| Relay `config-v2` | A blob written when the relay accepts heater settings from its own page or from the house over LoRa. It contains the four KaKu codes, temperature thresholds, actions for crossing each threshold, and the evaluation interval. The default interval is five minutes. |
| Relay `last-output` | A byte updated after a KaKu burst finishes. Bits 0 and 1 hold the last commanded ON/OFF states for heaters 1 and 2. Bits 2 and 3 indicate that a command has been sent for each heater. For example, `0x0D` means heater 1 was sent ON, heater 2 was sent OFF, and both states are known. |
| Relay `lora-session` | A 32-bit counter for the optional heater link. With the link configured, the relay starts at 1 on first boot and saves an incremented counter on each later boot. |

Names such as `otaPassword` identify entries. NVS encryption keys are created during a separate provisioning step. With the C6L's optional HMAC-based NVS encryption, the chip derives the AES-XTS keys at boot from a device-specific HMAC key programmed into eFuse. [ESP32-C6 NVS encryption](https://docs.espressif.com/projects/esp-idf/en/release-v5.5/esp32c6/api-reference/storage/nvs_encryption.html#nvs-encryption-hmac-peripheral-based-scheme)

## 3. Firmware files and OTA

The published host directory is `/home/stefan/projects/esp32/firmware_microblocks_lvgl/greenhouse`. Both Nginx and the relay read this tree. The relay sees it as `/run/greenhouse/catalog`.

| Gateway | Directory under `/greenhouse/` | Catalog `target` | Application slots |
| --- | --- | --- | --- |
| T190 house gateway | `t190-gateway/` | `heltec-t190-wifi-gateway` | `0x10000` and `0x410000`, each 4 MiB |
| T190 BLE relay | `t190-relay/` | `heltec-t190-ble-relay` | `0x10000` and `0x410000`, each 4 MiB |
| C6L BLE relay | `c6l-relay/` | `m5stack-unit-c6l-ble-relay` | `0x10000` and `0x200000`, each 1,984 KiB |

Build the project listed in [System overview](#1-system-overview) and publish its app-only `firmware.bin` under a unique release filename in the matching directory. That directory holds `index.html` for browser downloads and `index.json` for OTA. Each `index.json` uses `schema: 1`, the target from the table, and a `releases` array. Every release entry has `version`, `file`, `size_bytes`, and `sha256`. The `file` field is the exact filename, including `.bin`, within that same directory.

### Online pull and local upload

1. Open **Online firmware update**. On the remote house page, the VPS reads the mounted catalog at `GET /firmware/online/catalog` using `TUNNEL_GATEWAY_TARGET`. For the BLE relay, enter the firmware download credentials and click **Load firmware list** to fetch that board's catalog.
2. On the LAN, enter the same credentials and click **Load firmware list**. The browser submits a job to the device and polls its request ID about every 1.2 seconds. On the BLE relay, a LAN list request or LAN-initiated download briefly pauses the remote tunnel to reuse TLS memory. It reconnects automatically. **List available firmware** opens the protected server listing with exact filenames.
3. **Download and install** posts the selected file and credentials to the device. It opens HTTPS directly to Nginx, checks for a 401 challenge without credentials, then fetches the catalog with Basic Auth. It validates the catalog target, file entry, and length. It streams the image in 2 KiB chunks into the inactive slot and compares its SHA-256 with the protected catalog. It verifies the HTTPS certificate and hostname.
4. The device selects the new boot slot and restarts after the download and image checks succeed. An interrupted or invalid download keeps the existing boot selection. With bootloader rollback enabled, the application confirms a pending image after startup checks or requests rollback to the previous bootable image. The house startup check covers settings and history. The relay check covers its maintenance storage and task.
5. The browser polls the status route every second for the phase, percentage, message, and firmware version. The T190 house TFT and C6L OLED show an OTA progress bar. The T190 BLE relay TFT shows the phase and percentage. Expect a brief loss of contact during reboot. The relay resumes maintenance Wi-Fi for the OTA restart. After the new build boots successfully, the download password becomes the device's local OTA password for `admin`.

The separate `/firmware` page uploads a local app-only binary over home Wi-Fi using multipart HTTP. It requires the device's OTA login and the upload header set by its own web form. The VPS exposes the online pull routes. Use USB for the initial partition layout or recovery. A normal app-only update preserves settings and the house LittleFS history. [T190 house partitions](../projects/heltec-t190-wifi-gateway/partitions.csv) · [T190 relay partitions](../projects/heltec-t190-ble-relay/partitions.csv) · [C6L relay partitions](../projects/m5stack-unit-c6l-ble-relay/partitions.csv)

### Change the shared firmware and OTA password

Run the [password rotation script](../deploy/firmware/rotate-ota-password.py) from a Mac terminal with Python 3, OpenSSH, and `htpasswd`. Turn on maintenance Wi-Fi on the BLE relay first. Both gateways need their currently installed releases in their protected catalogs.

```sh
python3 deploy/firmware/rotate-ota-password.py
```

1. The script asks for the new password twice with hidden input. It creates a bcrypt hash and connects to `stefan@pt.ste7an.nl` over SSH, prompting for the VPS password if needed.
2. The VPS updates the firmware server's `admin` entry or replaces its legacy `greenhouse-update` entry, then restarts Nginx to load the file. The script tests that the new password opens the protected catalog over HTTPS and that an anonymous request still gets a login challenge.
3. The script reads each gateway's running version and selects the matching release from its board's catalog. It runs the normal **Online firmware update** on the house gateway first, then on the BLE relay. Each gateway downloads and verifies an app-only copy of its current release before selecting the other OTA slot. Wi-Fi settings, heater settings, and history are stored separately from those slots.
4. Before restarting, the gateway stages the new password and the destination slot address as `otaNextLogin` in NVS. On successful startup in that slot, it copies the password to `otaPassword` and clears the staged entry. The script checks update progress, the reboot, and the reported firmware version.

Use `admin` and the shared password on the firmware website and on each synchronized gateway's LAN `/firmware` page. The relay's **Turn Wi-Fi off** form also uses that password. Use the Portainer stack variables above to update the dashboard's separate credential store.

If a gateway was offline or its update failed, check the script's output and use `python3 deploy/firmware/rotate-ota-password.py --sync-only` to repeat the gateway sync with the current firmware download password. To reuse an authenticated SSH session, pass `--control-path /path/to/ssh.sock`.

## 4. Tunnel protocol and browser updates

### Device WebSocket protocol

The ESP32 waits for station Wi-Fi and a plausible clock before opening a TLS WebSocket. The firmware's default trust anchor is Let's Encrypt ISRG Root X1. The upgrade request carries `Authorization: Bearer <device-token>`. Python checks the expected header and keeps one active socket per role, replacing an earlier socket for the same role when a new one connects. Public TLS terminates at Traefik. The private Docker hop forwards the upgraded connection to the relay.

```mermaid
sequenceDiagram
    participant B as Browser
    participant P as VPS relay behind Traefik
    participant T as Device tunnel task
    participant H as Device HTTP server
    T->>P: Outbound WSS with device bearer
    B->>P: GET /relay/api/status with dashboard login
    P->>T: Binary message containing GET /api/status HTTP/1.1
    T->>H: TCP to the device station IP, port 80
    H-->>T: HTTP response with JSON
    T-->>P: Binary response chunks, then text end
    P-->>B: HTTP status, selected headers and JSON body
```

- The VPS maps `/relay/...` to the greenhouse connection and removes the prefix from the device route. It forwards only the explicit paths in [`relay.py`](../deploy/tunnel/relay.py). It rebuilds the request with `Host: greenhouse`, `Connection: close` and, for POST, a Content-Type and Content-Length. The forwarding code uses the request path without the browser query string and translates allowed HEAD requests to GET for the device. Browser Authorization and other arbitrary headers stay at the VPS.
- Each request is one binary WebSocket message carrying raw HTTP with CRLF delimiters. Its total limit is 4,096 bytes. POST forwarding accepts URL-encoded forms and rejects an Origin header that differs from the configured HTTPS origin. Sensitive device forms also check their own CSRF token. Normal local browser requests reach the same HTTP handlers directly.
- The ESP32 reassembles received bytes before opening a local TCP connection. It combines nearby HTTP writes into WebSocket binary messages of up to 3,072 bytes on the T190 house gateway from v1.5, or 1,024 bytes on the BLE relay. At the end of the HTTP response it sends a WebSocket text message with exactly `end`. Python accumulates at most 256 KiB and parses the HTTP response, including chunked transfer encoding. It returns the final HTTP status and body, carries `Content-Type` and `X-CSRF-Token`, sets `Cache-Control: no-store`, and accepts only known redirect targets. For a greenhouse response it puts `/relay` back on such redirects.
- Each role has a separate lock and serves one in-flight request. The VPS waits up to 12 seconds to get the lock and 15 seconds for a device response. The device has a 2-second local TCP connect timeout and a 10-second response read window. Closing an incomplete exchange prevents a late response from being matched to a later request. The device uses a 20-second ping interval and a 15-second pong timeout. Python has a 30-second heartbeat. After disconnects the device retries from 2 seconds, backing off to at most 60 seconds. Its initial connection wait is 15 seconds.

See [the ESP32 tunnel task](../src/gateway/RemoteTunnel.cpp) and [the VPS protocol implementation](../deploy/tunnel/relay.py) for framing, buffering, and route handling.

### What refreshes in the browser

The browser uses regular HTTP requests. For remote access, the VPS carries those requests over the persistent device-to-VPS WebSocket. On the LAN the browser reaches the device's HTTP server directly.

| Page | Refresh and data source |
| --- | --- |
| House dashboard at `/` or `/history` | From T190 v1.9, loads `/api/history/recent` first. **Load all history** switches to `/api/history` for the tab. Polls `/api/status` two seconds after each completed refresh. Refetches the selected amount when the version or clock-ready flag changes. The history version contains the gateway boot session and history revision. |
| House **LoRa link** at `/lora` | The HTML page reloads every 10 seconds. It shows the two radio directions, report/probe counters, and the latest reported relay diagnostics. |
| Greenhouse dashboard at `/relay/` | Polls `/relay/api/status` every two seconds. With LAN access the route is simply `/api/status`. The JSON includes temperature, humidity, LoRa reply counters, IP, tunnel state and firmware version. |
| Heater controls | Poll `heater/status` about every 1.25 seconds while a submitted job is pending. |
| Online OTA | Polls the page's `/status` child route every second. A relay LAN catalog request uses its own short-lived polling job. |
| Wi-Fi scan | Starts by POST, then checks the result with GET about every 600 ms while the scan is in progress. |

The browser updates the current readings in place and redraws the table and graph when needed. The house dashboard uses JavaScript in [`Pages.cpp`](../src/gateway/Pages.cpp). The greenhouse dashboard uses [`RelayMaintenance.cpp`](../src/lora-relay/RelayMaintenance.cpp). History stays on the house gateway.

### Remote route boundaries

| Gateway | Forwarded reads | Forwarded writes |
| --- | --- | --- |
| House | `/`, `/history`, `/settings`, `/api/status`, `/api/history/recent`, `/api/history`, `/api/wifi/scan`, `/lora`, `/heaters`, `/heater/status`, `/firmware/online`, `/firmware/online/status` | Online firmware, Wi-Fi settings and scanning, history clear, supported Bluetooth and alert/sampling forms, and heater configuration and sends |
| Greenhouse | `/`, `/api/status`, `/settings`, `/api/wifi/scan`, `/heater/status`, `/firmware/online`, `/firmware/online/status` under `/relay` | Online firmware, Wi-Fi settings and scanning, Wi-Fi off, and heater configuration and sends under `/relay` |

The house dashboard starts with the latest 25 saved records from `/api/history/recent`. **Load all history** retrieves the full retained history from `/api/history` for that tab.

On the T190 dashboard, **Sync to Supabase** requests an immediate poll from the VPS collector. The relay handles `/cloud/sync` behind the existing HTTPS dashboard login and accepts a sync request from that origin. The collector queues the request on its private Docker network and reads the saved T190 history through the same tunnel. From the LAN dashboard, the button opens the HTTPS sync page for confirmation. **Grafana dashboard** opens the cloud history at `/analytics/d/greenhouse-overview`.

Both history API routes return compact arrays in the order the house gateway stored them.

| Record | Array fields |
| --- | --- |
| Sensor reading | Timestamp in Unix seconds, temperature in hundredths of °C, battery millivolts, rounded humidity percent, battery percent, pressure placeholder, high-resolution humidity placeholder, BLE RSSI at the relay, house Wi-Fi RSSI. New house readings add `null` in column 10 and the heater state mask in column 11. |
| Heater event | The same nine columns followed by action, command source, and LoRa uplink RSSI. The event has its own temperature, humidity, and BLE signal. Its unused battery and Wi-Fi fields contain placeholders. |

Heater actions are `1` for heater 1 on, `2` for heater 1 off, `3` for heater 2 on, and `4` for heater 2 off. Command sources are `0` for a temperature trigger, `1` for the greenhouse relay page, and `2` for the house page. A late heater event keeps its event time, so it can have an earlier timestamp than readings stored before it. The dashboard sorts by timestamp for display.

The reading's heater mask uses bits 2 and 3 to indicate whether heaters 1 and 2 have known states. Bits 0 and 1 indicate ON for those same heaters. These are commanded states reported by the relay. The **Readings** table shows **Unknown** if the relay state was unavailable or the reading predates state logging.

A timestamp of `0` indicates an unavailable wall-clock time. The house gateway can infer it from uptime after time sync in the same boot session. The table shows **Time unavailable** when it cannot. For battery fields, `0` mV indicates unavailable voltage, and `-1` indicates unavailable percentage.

Python serves the remote house catalog directly. On the greenhouse relay, **Load firmware list** sends the request to the device to read its own target catalog. The `/relay` redirect adds a trailing slash so browser-relative links stay under that prefix. After adding or changing a forwarded route, rebuild the deployed relay container as well as updating any affected firmware.

## 5. LoRa, logging and heater control

The T190 and C6L use their onboard SX1262 radios. Attach an 868 MHz antenna to each gateway before powering it. The firmware configures the radio over SPI through RadioLib for point-to-point LoRa at 869.525 MHz, SF7, 125 kHz bandwidth, coding rate 4/5, an eight-symbol preamble, and 5 dBm output. The driver uses a private sync word, explicit headers, and a two-byte CRC. [SX1262 driver](../src/shared/Sx1262Radio.cpp)

### Telemetry and acknowledgements

| Packet | Size | Purpose |
| --- | --- | --- |
| `GHR1` | 43 bytes | Temperature report with node and boot session, sequence, relay uptime/free heap, send and acknowledgement counts, BLE age, temperature, humidity, battery, BLE RSSI, and last downlink RSSI/SNR |
| `GHA1` | 16 bytes | Report acknowledgement echoing node, session and sequence |
| `GHP1` | 16 bytes | Probe used to check the link between reports |
| `GHK1` | 16 bytes | Matching probe acknowledgement |
| Heater status, command, or event | 48 bytes | Authenticated heater exchange in a probe reply slot |

The regular report and acknowledgement structs are packed little-endian. Temperature and humidity are in hundredths on the wire. Regular telemetry and its acknowledgements are plaintext. The greenhouse relay sends a sensor report every 30 seconds and normally probes every 10 seconds between reports. A report takes precedence over a probe. The house gateway usually listens, waits about 500 ms after receipt, and replies in that packet's window. After sending, the relay waits about 150 ms before switching its radio to receive. It uses a roughly 2.2-second timeout measured from the end of its transmission. A timeout can trigger radio reconfiguration. [Packet layouts and timing constants](../include/GreenhouseLora.h) · [Relay radio loop](../src/lora-relay/main.cpp)

The house gateway rejects duplicate or out-of-order sequences for the active relay session. A new relay boot session resets its link counters. House **Link online** expires after 30 seconds without packets once probes have been seen, or 90 seconds in report-only operation. A display can show a healthy LoRa link with stale temperature. Reports expire independently after 90 seconds, and a BLE temperature sample expires after five minutes. House history logging defaults to 30 seconds and only logs an eligible measurement when a report arrives. Increasing the house logging interval reduces history entries. It leaves the LoRa packet schedule unchanged.

For diagnosis, compare **Gateway replies accepted by radio** with **Replies confirmed by relay**. The first counts replies transmitted by the house radio. The second counts acknowledgements received by the greenhouse relay. Uplink RSSI/SNR is measured on the house radio. Downlink figures shown in the house dashboard were measured on the greenhouse radio and included in a subsequent report.

### Optional heater control

The greenhouse relay owns the four KaKu action slots and saves them in NVS. Each of the two thresholds can map a falling and a rising crossing to an action. A fresh BLE temperature is evaluated locally at the configured interval, **five minutes** by default. Local heater sensing and transmission continue with Wi-Fi off.

The house queues a settings change or a manual action and sends it in a reply slot opened by a heater probe from the greenhouse relay. That schedule gives each side a turn to transmit. From C6L v1.17 and T190 relay v1.2, the relay normally opens a slot every three seconds after an authenticated heater reply. Three consecutive missed heater replies restore the slower probe rate. Temperature reports still take precedence and may make a slot arrive later. Both firmware images need the same dedicated 16-byte `HeaterLoraKey` in the ignored `include/HeaterLora.local.h`. The heater protocol uses AES-CCM with a protected payload and authenticated header. Packet session, slot, ID and configuration revision track the current exchange and prevent outdated settings from being applied. The greenhouse relay reports the result back during a later probe. It queues heater events for the house to log. The house acknowledges events through the same exchange. After a full relay erasure, provision a new shared heater key in both images before using remote heater control again.

Connect the optional KaKu transmitter DATA and a common ground to the greenhouse relay. On the **T190 BLE relay**, DATA uses **GPIO2**, shared with QuickLink SDA. Leave QuickLink I²C free while using the transmitter. On the **C6L BLE relay**, DATA uses **GPIO5** on the Grove port.

Each action sends three bursts of three frames, with two seconds between bursts. The house history can show Heater 1 or 2 ON/OFF events with the event's available temperature, humidity and signal readings. The dashboard and device indicators report the last transmitted command. The relay saves that commanded state and restores it on reboot.

## 6. USB serial commands

Use the USB serial console at 115200 baud. Set the terminal to CR, LF or CR/LF and use the uppercase spellings below. After a relay reset, hold its user button for five seconds if you need to re-enable maintenance Wi-Fi.

| Device | Command | Result |
| --- | --- | --- |
| BLE relay | `BLE LIST` | Lists detected BLE thermometer addresses, RSSI and an encrypted-advertisement marker if applicable. Automatic selection waits for a single supported, fresh thermometer. |
| BLE relay | `BLE SELECT AA:BB:CC:DD:EE:FF` | Saves that thermometer address to NVS and starts following it. This selection survives ordinary restarts and app-only updates. |
| BLE relay | `LORA CHECK` | Reinitializes the onboard SX1262 when the radio is idle. Look for `SX1262 ready at 869.525 MHz` in the serial output. |
| House gateway and BLE relay | `OTA PASSWORD` | Generates, saves, and prints a new local OTA password for `admin`. On the BLE relay, that password also applies to the **Turn Wi-Fi off** form. |
| House gateway and BLE relay | `SETUP PASSWORD` | Prints that device's setup hotspot password over USB. Enable maintenance Wi-Fi on the BLE relay first. |
| House gateway | `STATUS` | Prints the saved sample interval and the shared radio pairing flag. Use **LoRa link** for live link status. |
| House gateway | `INTERVAL <seconds>` | Saves the house history sampling interval, 10–3,600 seconds. The LoRa report rate and heater evaluation interval are independent. |

Use the web **Settings** page for Wi-Fi and the **Heaters** page for heater control. [Relay CLI](../src/lora-relay/main.cpp) · [House settings commands](../src/shared/RadioSettings.cpp) · [OTA password handler](../src/gateway/FirmwareUpdate.cpp)

## 7. Troubleshooting

| Symptom | Check |
| --- | --- |
| LAN works, remote requests return 503 | Confirm the board's station Wi-Fi, clock and tunnel icon. Look for `Remote tunnel connected` over USB and verify the corresponding bearer token and Traefik device route. The greenhouse relay must have maintenance Wi-Fi enabled. |
| Remote route returns 404 while the LAN page works | Check the deployment's `relay.py` allowlist, the `/relay/` prefix, and whether `TUNNEL_RELAY_TOKEN` enables that role. Rebuild the stack if the server still uses an old relay image. |
| POST says to open the configured HTTPS hostname | Access the dashboard on the hostname configured by `TUNNEL_DOMAIN` and port. The origin comparison includes the port for non-443 deployments. |
| Firmware URL returns 401 | This is expected without the firmware username and password. If it persists with credentials, check the Nginx password file mount and realm. |
| Firmware URL returns 403 even with credentials | Check the Nginx mount and read permissions on the host image and its parent directories. Inspect the firmware container logs. |
| The remote list is empty or has old versions | For the T190 house, check `TUNNEL_GATEWAY_TARGET` and the mounted `t190-gateway/index.json`. For a BLE relay, use **Load firmware list** to fetch the catalog for its board. Check that the release is listed in the matching directory on the firmware server. |
| Relay LAN firmware list cannot connect over HTTPS | Check its time and TLS messages in USB logs. A LAN-initiated list or firmware download briefly pauses the remote tunnel while the relay reuses the TLS buffers. |
| LoRa reports arrive but the display shows missing replies | Check both antennas and compare the house radio reply count with the relay's confirmed count. Use `LORA CHECK` on the relay to reinitialize its SX1262 if needed. |
| LoRa is online but there is no temperature history | Confirm the selected BLE thermometer, sample freshness, and the house history status. Probe traffic alone cannot create a temperature sample. |

Use the [deployment files](../deploy), [LoRa and KaKu source](../src/lora-relay), and [LoRa test reports](README.md#test-reports) when diagnosing a deployed system.
