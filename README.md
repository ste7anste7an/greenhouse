# Greenhouse temperature monitor

This PlatformIO project implements the two-board setup from [the greenhouse design notes](greenhouse-sensor-design.md).

| Environment | Board | Role |
| --- | --- | --- |
| `cyd-proxy` | 2.4-inch capacitive CYD on COM13 | Joins home Wi-Fi, stores readings, serves the dashboard and settings, shows the two setup QR codes, and sends Pushover notifications. |
| `ttgo-t-display-sensor` | Original ESP32 TTGO T-Display on COM14 | Reads the DS18B20 on GPIO27. Shows battery voltage, proxy status, signal strength, the polling interval, and delivery statistics. Shows its IP during setup. |
| `ttgo-t-display-test` | Original ESP32 TTGO T-Display on COM14 | Sends a simulated 22.00 °C at each poll. The sensor display identifies the reading as simulated. |
| `m5stack-core2-sensor` | M5Stack Core2 on COM11 | Reads a DS18B20 on Port A GPIO32 and sends measurements over ESP-NOW. Shows proxy status, signal strength, the polling interval, and its IP in setup mode. |

The targets `lms-esp32` and `m5stack-core2` support the previous LMS sensor and Core2 proxy. The CYD uses an ILI9341 at 320 × 240 with SPI3, rotation 3, and a backlight on GPIO27. Its CST820 uses I²C1 with SDA on GPIO33, SCL on GPIO32, and mirrored X coordinates.

On the CYD, **Proxy RX** and **Sensor RX** show the ESP-NOW signal measured at each receiver in dBm. The clock below the title synchronizes over NTP and displays Central European local time for metropolitan France and the Netherlands. Tap **Proxy QR** or **Sensor QR** to open the corresponding Wi-Fi code.
The screen goes dark after 10 seconds without a touch. Tap once to wake it, then use the buttons. On either QR screen, the full-width **Back** button returns to the dashboard.
The onboard RGB LED stays off in normal operation. When a current temperature is outside the configured limits, the default is a 200 ms red flash at 10% brightness every 10 seconds, including when the screen is off. Open **Settings → Temperature alarm LED** to turn flashes on or off, choose the color and brightness, or set the period between flashes.

## Wire the probe

For the **TTGO T-Display**, connect the DS18B20's DQ to **GPIO27**, VDD to **3V3**, and GND to **GND**. Connect a 4.7 kΩ pull-up from DQ to 3V3. [T-Display pinout](https://wiki.lilygo.cc/products/t-display-series/t-display/) [DS18B20 datasheet](https://www.analog.com/media/en/technical-documentation/data-sheets/ds18b20.pdf)

For the **Core2**, use the following connections. [Core2 pinout](https://docs.m5stack.com/en/core/Core2)

| Connection | Wire to |
| --- | --- |
| DS18B20 DQ | **Port A GPIO32**, yellow on the Core2 cable |
| DS18B20 VDD | Core2 **3.3 V**, pin **12** on the underside M-Bus connector |
| DS18B20 GND | **Port A GND**, black on the Core2 cable |

The original Core2 has a **5.1 kΩ** pull-up from GPIO32 to 3.3 V. A bare DS18B20 can use Port A's red 5 V wire for VDD with that onboard pull-up. On boards without the onboard pull-up, add **4.7 kΩ** from DQ to **3.3 V**. Use 3.3 V for any probe module that pulls its data line up to its own supply. [Core2 schematic](https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/644/CORE2_V1.0_SCH.pdf) [DS18B20 datasheet](https://www.analog.com/media/en/technical-documentation/data-sheets/ds18b20.pdf)

## Build and upload

1. Open this folder in PlatformIO and build both targets with `pio run`. Use the PlatformIO terminal for the commands below. Run `pio device list` to identify each USB serial port.
2. With the correct boards connected, upload their targets. Adjust the COM ports if Windows assigns different ones.

   ```powershell
   pio run -e cyd-proxy -t upload --upload-port COM13
   pio run -e ttgo-t-display-sensor -t upload --upload-port COM14
   ```

Use `ttgo-t-display-test` in the sensor upload command to test without a probe. The CYD receives and records the simulated 22.00 °C through the normal ESP-NOW path. Upload `ttgo-t-display-sensor` after wiring the DS18B20 to take real readings.

## Configure the proxy first

1. Tap **Proxy QR** on the CYD. Scan the QR to join `Greenhouse-Proxy-XXXXXX`. Tap the phone's sign-in prompt or open **http://192.168.4.1/**. On the **Greenhouse proxy setup** page, open settings and sign in as **admin** with the initial web password **admin** or your saved login password.
2. Enter the SSID and password of your **2.4 GHz** home network and save. The CYD joins your home Wi-Fi and turns off its setup network. Tap **Back** to return to the dashboard and see the IP address.
3. Switch your phone back to home Wi-Fi and open the proxy's address. Sign in as **admin** with the default web password **admin** or your saved password. Use **Login → Change login password** on either board's web page to save an 8- to 64-character password. Enter **admin** to restore the default web password.
4. Both boards display the default setup Wi-Fi password **admin123** while it is active. To replace it, enter 8 to 32 printable characters under **Settings → Setup Wi-Fi** on the proxy. The paired sensor and its setup network use the new password after the next successful poll.

## Pair from a phone

1. In **Settings → Sensor pairing** on the proxy, enter or generate a password of 6 to 64 printable characters and select **Start pairing**. The pairing window stays open for five minutes.
2. Reset the sensor. A fresh sensor opens setup automatically. Join the **Greenhouse-Sensor-XXXXXX** network shown on its display using **admin123**. Once paired, use **Sensor QR** on the CYD to reconnect to sensor setup. To reopen setup on a paired sensor, hold the TTGO's **S1 (GPIO35)** for about half a second during startup, or use the Core2's left touch button **A**. Tap your phone's sign-in prompt or open **http://192.168.4.1/**.
3. On the **Greenhouse sensor setup** page, open settings and sign in as **admin** with the initial web password **admin** or your saved login password. Enter the pairing password from the proxy, choose the sensor's fallback interval, and select **Save and start measuring**. If pairing fails, reconnect to setup Wi-Fi and retry.
4. On an ordinary reset or power-up, the sensor measures on its own and applies the gateway's current interval from the authenticated reply. If the gateway is still starting, the sensor retries twice within about 20 seconds each, then uses its saved fallback interval.

### Restore factory settings

- **CYD proxy.** Press and release **RESET**. Within three seconds, press **BOOT** and hold it for about 2.5 seconds. The CYD restarts into setup Wi-Fi. Its saved temperature history is retained.
- **TTGO T-Display sensor.** Hold **S1 (GPIO35)** while pressing and releasing **RST**. Keep holding S1 for about 2.5 seconds during startup. The sensor opens its setup Wi-Fi.
- **Core2 sensor.** Hold the right touch button **C** during startup for about 2.5 seconds.

Reset restores the setup Wi-Fi password **admin123** and web login **admin / admin**. It clears saved pairing and sampling settings. On the CYD it also clears the home Wi-Fi, alarm, and Pushover settings.

The boards use the setup password during a CPace password-authenticated exchange and save the resulting 32-byte radio key. Subsequent readings and interval replies use Mbed TLS DTLS 1.2 with ephemeral elliptic-curve Diffie–Hellman. [CPace implementation](lib/CPace/README.md) [ESP-IDF Mbed TLS documentation](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-reference/protocols/mbedtls.html)

The optional USB maintenance tool can also install a 32-byte radio key directly or set the sensor's fallback interval.

   ```powershell
   & "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" .\tools\pair-radio.py --gateway COM13 --sensor COM14
   ```

Use `--custom-secret` to enter an existing radio key as 64 hex digits or `--sensor COM14 --interval 120` to set the sensor's fallback interval to two minutes.

## Sampling and notifications

1. In **Settings → Sampling**, choose an interval from **10 to 3,600 seconds**. The sensor applies it after its next acknowledged reading. It uses its configured startup interval after a reset until it reaches the proxy.
2. In **Settings → Temperature limits**, set the lower and upper limits and enable each alarm as needed. The low alarm fires strictly below the lower limit. The high alarm fires strictly above the upper limit. The proxy displays the active alarm and sends notifications when Pushover is configured.
3. In **Settings → Pushover**, enter the application API token and user or group key, then save. Select **Show saved Pushover keys** to inspect the saved values. Once the proxy synchronizes its clock, select **Send test notification**. You can also enable an alert after three sampling intervals without readings. [Pushover Message API](https://pushover.net/api)
4. Reset the sensor for an immediate reading. The TTGO keeps its screen off during scheduled polls. Press **S1 (IO35)** to show the latest status for 10 seconds. The sensor keeps its regular polling schedule through the display wake-up. Check the temperature on the CYD or open the web dashboard for the graph and table.

## Operation

- Both radios use the Netherlands 2.4 GHz channel range, 1–13. The sensor remembers the proxy's channel, searches if it loses contact, and buffers up to 24 readings. During a continuing outage it repeats the full channel search about every five minutes.
- On the TTGO, **Sensor RX** shows the signal received from the proxy, and **Proxy RX** shows the signal the proxy received from the TTGO. **Sent** and **Missed** count acknowledged and unacknowledged polls since startup. **Q** shows the current backlog. Battery voltage is measured at the battery terminal, which the charger can bias while USB is connected. [T-Display schematic](https://github.com/Xinyuan-LilyGO/TTGO-T-Display/blob/master/schematic/ESP32-TFT(6-26).pdf)
- The gateway keeps the latest 1,008 received readings in flash, about seven days at the normal cadence. It acknowledges a reading after writing it and uses the sensor's boot session and sequence number to recognize retries. Readings received before the gateway obtains network time appear in the table once received and gain timestamps if time synchronizes during the same gateway boot.
- The dashboard refreshes every 30 seconds. It uses the browser's local time zone and runs entirely on the gateway. The dashboard and settings use local HTTP with Digest authentication. Pushover requests use verified HTTPS.

The CYD uses dedicated `ghsettings` and `ghhistory` flash partitions. On first boot it initializes erased partitions. If a reused proxy reports `Could not open history storage`, check whether previous firmware left data at the [history partition's address](partitions/cyd-proxy.csv) before reinitializing that region.
