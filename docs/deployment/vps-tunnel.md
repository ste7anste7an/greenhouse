# Greenhouse tunnel

The ESP32 opens a TLS WebSocket to your VPS. Caddy serves the existing greenhouse dashboard over HTTPS and prompts for a browser login. The relay forwards dashboard, API, and supported settings requests over the device connection. Only Caddy publishes ports. The tunnel uses one upstream request at a time and returns a service-unavailable response while the board is offline.

Supported targets are `lilygo-wrover-ble-proxy`, `m5stack-core2-ble-proxy`, `esp32-cam-ble-proxy`, `ttgo-headless-ble-proxy`, and `ttgo-lora-gateway`.

The [LoRa greenhouse technical guide](../lora-greenhouse-technical-guide.md)
describes the two-gateway Traefik deployment and its tunnel protocol.

## On the VPS

1. Point `pt.ste7an.nl` at the VPS. Make TCP port 7777 available for HTTPS and port 80 available for Caddy's Let's Encrypt HTTP-01 certificate validation. The stack serves the dashboard and device tunnel on 7777.
2. Run these commands from [`deploy/tunnel`](../../deploy/tunnel) on the VPS. The Caddy command prompts for your browser password. Use a strong password that differs from the device token.

   ```sh
   umask 077
   cp .env.example .env
   docker run --rm -it caddy:2-alpine caddy hash-password
   openssl rand -hex 32
   ```

3. Edit `.env`. Keep `TUNNEL_DOMAIN=pt.ste7an.nl` and `TUNNEL_PORT=7777`, choose `TUNNEL_ADMIN_USER`, and paste the password hash and generated token into `TUNNEL_ADMIN_HASH` and `TUNNEL_DEVICE_TOKEN`. Keep the single quotes around the bcrypt hash.
4. Start the stack.

   ```sh
   docker compose up -d --build
   ```

### If another service already uses port 80

Use the existing-certificate override with Docker Compose 2.24.4 or newer. It publishes only port 7777 and leaves the existing web server in place. Keep your current `.env`.

1. In `deploy/tunnel` on the VPS, create `tls/` with mode 700. Copy the full certificate chain for `pt.ste7an.nl` to `tls/fullchain.pem` and its matching private key to `tls/privkey.pem`. Keep the key readable only by its owner. Use a valid Let's Encrypt certificate compatible with the ESP32's ISRG Root X1 trust anchor.
2. Start the stack with both Compose files.

   ```sh
   docker compose -f docker-compose.yaml -f docker-compose.existing-cert.yaml up -d --build
   ```

The service that issued the certificate still handles renewal. After renewal, refresh the two copies and restart the tunnel's Caddy service with the same Compose files. If you have no certificate for `pt.ste7an.nl`, have the service on port 80 issue one for that hostname, or obtain it with a DNS-01 challenge.

### Use an existing Traefik instead of Caddy

Use [docker-compose.traefik.yaml](../../deploy/tunnel/docker-compose.traefik.yaml) as a standalone Compose file. It joins the external `proxy` network and uses Traefik's `websecure` entrypoint on 443. It publishes no host ports.

1. Point `greenhouse.ste7an.nl` at the VPS and set `TUNNEL_DOMAIN=greenhouse.ste7an.nl` in your existing `.env`. You can reuse the browser username, bcrypt hash, and ESP32 token. Keep the hash single-quoted. This Compose file sets the relay port to 443 regardless of the previous Caddy port.
2. Use the same TLS setup as your other `websecure` routes. The two greenhouse routers inherit the entrypoint's TLS configuration. If your Traefik config enables TLS per router, give both routers a `traefik.http.routers.<router>.tls: "true"` label, using `greenhouse-device` and `greenhouse-dashboard` in place of `<router>`. If Traefik needs to issue a certificate for this hostname and the entrypoint has no default resolver, set `traefik.http.routers.<router>.tls.certresolver` on both routers to your existing Let's Encrypt resolver name. The ESP32 firmware trusts certificates chaining to ISRG Root X1.
3. Start the relay from `deploy/tunnel`. Use the same Compose project name as your prior attempt to reuse the relay container configuration.

   ```sh
   docker compose -f docker-compose.traefik.yaml up -d --build
   ```

Open `https://greenhouse.ste7an.nl/` for the dashboard. For this deployment, set `Esp32TunnelUrl` to `wss://greenhouse.ste7an.nl/__tunnel` when building the firmware below. Traefik applies browser login to the dashboard. The specific `/__tunnel` route passes the device's bearer token to the relay for verification.

## On the ESP32

Create the Git-ignored `include/Esp32Tunnel.local.h` at the repository root. Replace the hostname and token with the VPS values.

```cpp
#pragma once

constexpr char Esp32TunnelUrl[] = "wss://pt.ste7an.nl:7777/__tunnel";
constexpr char Esp32TunnelToken[] = "paste-your-64-character-lowercase-hex-token-here";
```

For a running stack, use its existing `TUNNEL_DEVICE_TOKEN` from the VPS-side `.env`. The browser password is the one you entered when generating `TUNNEL_ADMIN_HASH`. If you forgot it, generate a fresh bcrypt hash and recreate the running services with the same Compose command. The device token and browser credentials are independent.

Build and flash the target that matches your hardware. For the house TTGO LoRa gateway, use `ttgo-lora-gateway`. The remote **LoRa link** page requires a relay image built from the current `relay.py`.

For the Core2 Bluetooth proxy:

```sh
pio run -e m5stack-core2-ble-proxy -t upload
```

For LilyGO, use `lilygo-wrover-ble-proxy`. A LilyGO board already prepared for OTA can receive the resulting `firmware.bin` from its local firmware update page. Keep builds that contain the device token private.

Once the ESP32 has Wi-Fi and has set its clock, its serial console reports `Remote tunnel connected`. Browse to `https://pt.ste7an.nl:7777/` and sign in. The ESP32 validates the server hostname and the Let's Encrypt ISRG Root X1 certificate chain. A build without the local tunnel header has the tunnel disabled.

## Download firmware from the protected firmware server

The `ttgo-lora-gateway-ota-v1-2` build adds **Settings → Online firmware update**. On the dashboard, choose a published firmware file and sign in to the firmware server with its download username and password. From gateway v1.7 and relay v1.6, the online updater uses that one password. After an online update boots successfully, the same password becomes the local OTA password (username `admin`) and, on the relay, authorizes the **Turn Wi-Fi off** form. The VPS relay forwards only the authenticated form. The gateway downloads the image over HTTPS directly from `https://firmware.ste7an.nl/greenhouse/`. From v1.4 onward, the web page and the TTGO display show download progress, verification, and restart status. The remote connection briefly drops during reboot. The greenhouse relay keeps its tunnel open during remote downloads from relay v1.7 onward.

From v1.6, the remote update page offers a firmware dropdown. The Traefik relay serves the list from the read-only firmware directory mount. Set `TUNNEL_FIRMWARE_DIRECTORY` if the VPS firmware directory differs from the Compose default. The download server still requires its own credentials. From relay v1.17, enter the download credentials and click **Load firmware list** to populate the dropdown from the protected catalog on the LAN. From relay v1.18, LAN-initiated list requests and downloads briefly pause the relay's tunnel to reuse TLS memory.

Publish app-only images alongside `index.json` in the protected directory. The schema-1 catalog targets `ttgo-lora-gateway-ota` and lists each relative filename, size in bytes and SHA-256. Install v1.2 or newer to retain the online updater.

## Greenhouse TTGO maintenance

The `ttgo-lora-relay-ota` build starts with Wi-Fi off. While it is running, hold **S1** for five seconds to toggle maintenance Wi-Fi. It uses the home Wi-Fi credentials in the Git-ignored `Esp32RelayWifi.local.h`. A flashing Wi-Fi icon indicates connection in progress. A green icon and IP address indicate a connection. BLE scanning and LoRa reports/probes run in both modes. The relay uses a lower-memory BLE scanner so it can also maintain the TLS connection.

Use a separate 64-character lowercase hex `TUNNEL_RELAY_TOKEN` on the VPS and in the Git-ignored `include/Esp32RelayTunnel.local.h` as `Esp32TunnelToken`. Set `Esp32TunnelUrl` in that file to `wss://greenhouse.ste7an.nl/__relay_tunnel`. The updated Traefik Compose exposes the authenticated relay dashboard at `https://greenhouse.ste7an.nl/relay/`. Its **Turn Wi-Fi off** form uses the relay's OTA password, generated once with `OTA PASSWORD` at 115200 baud on the relay USB console. Holding S1 for five seconds also turns Wi-Fi off.

The first installation uses the relay's two-slot USB partition layout. It preserves the NVS partition used for BLE selection. Publish app-only relay images under the protected `firmware.ste7an.nl/greenhouse/relay/` directory, with a separate schema-1 catalog targeting `ttgo-lora-relay-ota`. The relay's online updater downloads from that directory. It resumes maintenance Wi-Fi once after an OTA restart for remote verification. A fresh power-on defaults to Wi-Fi off.

On the house TTGO and greenhouse relay, **Wi-Fi settings → Scan Wi-Fi networks** lists visible networks by signal strength with their access-point MAC addresses. When joining or reconnecting, each board checks all channels and tries the strongest compatible access point for the saved network name first. The settings page shows the connected network name, access-point MAC address, and signal strength. If the house gateway cannot join, or if the relay cannot join after enabling maintenance Wi-Fi, its display shows a QR code to join the setup network. The setup network password is `admin123`. Tap the device's network sign-in prompt to open Settings, or visit `http://192.168.4.1/settings` manually. The relay only starts its setup network when maintenance Wi-Fi is enabled.

The TTGO display header shows a link icon that blinks yellow until its tunnel connects and stays green while connected. The greenhouse relay shows it during maintenance Wi-Fi.

The same dashboard stays available at `http://<ESP-IP>/` on your Wi-Fi, including when the VPS is down. Use the local address for Wi-Fi provisioning and firmware uploads. The relay exposes the web dashboard, readings, history, and supported Bluetooth and alert controls. Both the device tunnel and browser login terminate at the VPS.
