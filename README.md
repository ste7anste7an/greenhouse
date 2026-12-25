# Greenhouse monitor

A CYD ESP32 or FireBeetle 2 ESP32-C6 serves the greenhouse dashboard, records readings, and sends optional Pushover alerts.

| Setup | Proxy firmware | Sensor | Measurements |
| --- | --- | --- | --- |
| ESP-NOW | `cyd-proxy` | Original TTGO T-Display with a DS18B20 probe | Probe temperature, TTGO battery voltage, and link signal |
| Bluetooth LE | `cyd-ble-proxy` | Xiaomi Mi Temperature and Humidity Monitor **MJ_HT_V1 (LYWSDCGQ/01ZM)** | Temperature, relative humidity, battery percentage, and Bluetooth signal |
| Bluetooth LE on ESP32-WROVER | `wrover-ble-proxy` | Xiaomi **MJ_HT_V1 (LYWSDCGQ/01ZM)** | Same BLE readings with the LMS-ESP32v2 display and touch pinout |
| Zigbee | `firebeetle-c6-zigbee-proxy` | Aqara **WSDCGQ11LM** | Temperature, relative humidity, pressure, battery, and Zigbee link quality |

The CYD builds share their Wi-Fi settings, interval setting, and history. Reflash the CYD with the desired build to change sensor types. The ESP-NOW pairing and Bluetooth monitor selection are saved separately.

[Implementation guide](IMPLEMENTATION.md) · [Original design notes](greenhouse-sensor-design.md) · [Xiaomi monitor specifications](https://www.mi.com/uk/mi-temperature-and-humidity-monitor/)

## Build and upload

Open this repository in PlatformIO. Run `pio device list` to identify the boards. The examples use COM13 for the CYD and COM14 for the TTGO. Replace them with your ports. If the CYD needs manual download mode, hold **BOOT**, tap and release **RESET**, then release **BOOT** before uploading.

**ESP-NOW CYD and TTGO**

```powershell
pio run -e cyd-proxy -e ttgo-t-display-sensor
pio run -e cyd-proxy -t upload --upload-port COM13
pio run -e ttgo-t-display-sensor -t upload --upload-port COM14
```

**Bluetooth CYD**

```powershell
pio run -e cyd-ble-proxy
pio run -e cyd-ble-proxy -t upload --upload-port COM13
```

**Headless Bluetooth proxy on a standard ESP32**

```sh
pio run -e esp32-ble-proxy
pio run -e esp32-ble-proxy -t upload
```

This target uses the standard `esp32dev` board with 4 MB flash. It serves the LMS BLE dashboard and settings on port 80. The serial console at 115200 baud prints the dashboard IP after Wi-Fi connects.

For a headless LilyGO ESP32-WROVER with 4 MB flash, use `pio run -e lilygo-wrover-ble-proxy -t upload`. This target requires `include/Esp32Wifi.local.h` and always uses the credentials compiled from it. If the home network connection fails, join the `Greenhouse-Proxy-…` access point with password `admin123` and open `http://192.168.4.1/` for the dashboard. The target uses PSRAM to cache history. While connected to home Wi-Fi, BLE proxies log Wi-Fi RSSI once a minute if they have seen no supported Bluetooth thermometer in the last five minutes.

To compile in Wi-Fi defaults, define `constexpr char Esp32WifiSsid[]` and `constexpr char Esp32WifiPassword[]` in the Git-ignored `include/Esp32Wifi.local.h`. Saved Wi-Fi settings take precedence. Keep firmware built with that header in the ignored `firmware/esp32/private/` directory.

#### LilyGO firmware updates over Wi-Fi

1. Flash the OTA-enabled layout once over USB with `pio run -e lilygo-wrover-ble-proxy -t upload`. If upgrading from the old layout, back up the device first. The new partition table moves settings and starts a fresh history volume. Record the selected thermometer and alert settings before flashing so you can re-enter them. To preserve settings on an existing board with the old `cyd-proxy.csv` layout, back up the 0x5000-byte NVS partition at 0x250000 with esptool and restore it to 0x3fb000 after the USB upload.
2. Open the serial monitor at 115200 baud and send `OTA PASSWORD` followed by Enter. Save the generated password. Each use of this command replaces the previous password.
3. For each Wi-Fi update, run `pio run -e lilygo-wrover-ble-proxy`. On your trusted home network, open the gateway's **Settings → Firmware update** and sign in as `admin` with the generated password. Upload `.pio/build/lilygo-wrover-ble-proxy/firmware.bin`. The app-only image goes into the inactive slot and the gateway restarts after validating it.

Each slot holds 1,966,080 bytes. Use the image from this exact PlatformIO target, since several builds run on the same ESP32 chip. The update page is available only through the gateway's home Wi-Fi interface. Keep the firmware binary private because it contains the compiled Wi-Fi credentials.

**Bluetooth ESP32-WROVER with ST7789 and CST820**

```sh
pio run -e wrover-ble-proxy
```

For PlatformIO upload, add `-t upload --upload-port` followed by the WROVER's serial port. The target uses a 4 MB flash layout and supports the 2 MB PSRAM module. The [merged firmware image](firmware/wrover/wrover-ble-proxy.bin) is written at offset `0x0` when flashing with esptool.

For an LMS-ESP32v2 with an ESP32-PICO-V3-02, use `pio run -e lms-esp32v2-ble-proxy` and the [LMS-ESP32v2 firmware image](firmware/wrover/lms-esp32v2-ble-proxy.bin). This target uses the same wiring with the PICO's 8 MB flash configuration.

| Peripheral | Wiring |
| --- | --- |
| ST7789 on SPI3 | MOSI GPIO26, SCLK GPIO15, CS GPIO14, DC GPIO27, RESET GPIO13, backlight GPIO12 |
| CST820 on I²C1 | SDA GPIO32, SCL GPIO33 |
| NeoPixel | Data GPIO25. Configure it under **Settings → Temperature alarm LED**. |

The ST7789 uses a 240 × 280 panel with row offset 20, inversion enabled, and rotation 1 for a 280 × 240 landscape display. Touch uses rotation 0 with Y flipped. GPIO12 selects the flash supply voltage at reset, so the backlight circuit must preserve the module's boot strap level. [Espressif GPIO12 guidance](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-reference/peripherals/sd_pullup_requirements.html)

Use the **Proxy QR** setup flow and select the Bluetooth monitor under **Settings**. The dashboard and settings open without a web login, as on the CYD BLE build. The WROVER caches history in PSRAM when available and streams directly from flash if the cache cannot be allocated.

For private Wi-Fi defaults, define `constexpr char WroverWifiSsid[]` and `constexpr char WroverWifiPassword[]` in the Git-ignored `include/WroverWifi.local.h` before building. Both PSRAM targets use these defaults when no settings are saved. Keep any firmware built with that header private. The binaries in `firmware/wrover/` are for distribution, and local builds with Wi-Fi credentials belong in the ignored `firmware/wrover/private/` directory.

**FireBeetle 2 ESP32-C6 v1.0 Zigbee proxy**

```powershell
pio run -e firebeetle-c6-zigbee-proxy
pio device list
pio run -e firebeetle-c6-zigbee-proxy -t upload --upload-port COMxx
```

Replace `COMxx` with the FireBeetle's port. The first build downloads the ESP32-C6 Arduino toolchain.

For a brownout diagnostic, use `firebeetle-c6-zigbee-brownout-test`. It disables detection when the application starts. Use `firebeetle-c6-zigbee-proxy` to restore the normal firmware after the test.

A plain `pio run` builds the ESP-NOW pair. To test that setup before wiring a DS18B20, upload `ttgo-t-display-test` to the TTGO. It sends a simulated **22.00 °C** and labels it on the sensor display. Use `ttgo-t-display-sensor` for probe readings.

For a TTGO with a wired DS18B20 that serves the dashboard directly over Wi-Fi, use the [standalone TTGO Wi-Fi sensor project](projects/ttgo-wifi-sensor/README.md).

For FireBeetle USB serial output from standard Zigbee thermometers, use the [Zigbee serial reader project](projects/firebeetle-zigbee-serial/README.md).

To relay those readings to Wi-Fi through the LMS-ESP32v2 touchscreen, build `lms-esp32v2-zigbee-uart-proxy` and follow the [FireBeetle-to-LMS UART wiring](projects/firebeetle-zigbee-serial/README.md#forward-readings-to-the-lms-touchscreen-proxy).

For an original M5Stack Core2 touchscreen, use `m5stack-core2-zigbee-uart-proxy` and the [Core2 Port A UART wiring](projects/firebeetle-zigbee-serial/README.md#forward-readings-to-the-m5stack-core2).

## Connect the CYD to home Wi-Fi

1. Tap the CYD to wake the screen, then tap **Proxy QR**. Scan the code or join **Greenhouse-Proxy-XXXXXX** manually. The default setup Wi-Fi password is **admin123**.
2. Open the phone's network sign-in prompt or visit **http://192.168.4.1/**. Tap **Open settings**. Both CYD builds allow anyone who can reach the proxy to open the dashboard and change settings without a web login.
3. Save your **2.4 GHz** home network under **Settings → Home Wi-Fi**. Once the CYD connects, tap **Back** and read its IP address on the screen. Return your phone to home Wi-Fi and open that address.
4. To change the setup network password, open **Settings → Setup Wi-Fi** and enter 8–32 printable characters.

The CYD opens its setup Wi-Fi when it has no home network or cannot connect. The Bluetooth build displays **Proxy QR**. The ESP-NOW build also displays **Sensor QR** for the paired sensor. The first touch after the CYD screen goes dark wakes the display. Tap again to use a button.

## ESP-NOW setup

### Wire the TTGO probe

| DS18B20 connection | TTGO T-Display |
| --- | --- |
| DQ (data) | GPIO27 |
| VDD | 3V3 |
| GND | GND |
| Pull-up | 4.7 kΩ from DQ to 3V3 |

[T-Display pinout](https://wiki.lilygo.cc/products/t-display-series/t-display/) · [DS18B20 datasheet](https://www.analog.com/media/en/technical-documentation/data-sheets/ds18b20.pdf)

### Pair the sensor

1. Open **Settings → Sensor pairing** on the CYD. Enter a pairing password of 6–64 printable characters or use **Generate password**, then select **Start pairing**. The pairing window lasts five minutes.
2. Reset the TTGO. A fresh sensor opens setup automatically. Join the **Greenhouse-Sensor-XXXXXX** network shown on its display using **admin123**, then open **http://192.168.4.1/**.
3. Open settings and sign in as **admin** with the sensor's web password, which defaults to **admin**. Enter the same pairing password, choose a fallback interval, and select **Save and start measuring**.
4. Rejoin home Wi-Fi and open the CYD's dashboard. Check for **Sensor online** and a current temperature.

The paired TTGO receives the CYD's setup Wi-Fi profile and poll interval in its authenticated replies. To reopen setup, hold **S1 (GPIO35)** for about half a second during TTGO startup. Use **Sensor QR** on the CYD once the sensor has received its shared profile. The TTGO shows its current setup network and IP address during setup.

**Settings → Sampling** controls the poll interval from 10 to 3,600 seconds. The sensor starts with its saved fallback value and applies the CYD's value after an acknowledged reading. In normal operation, tap **S1** for a 10-second status view with the latest local probe temperature. The TTGO keeps its scheduled readings active with the screen off and buffers up to 24 samples while the link is down.

## Bluetooth setup

1. Power the Xiaomi **LYWSDCGQ/01ZM** monitor near the CYD.
2. Under **Settings → Bluetooth sensor**, select the **MJ_HT_V1** monitor and click **Use this monitor**. Use **Refresh Bluetooth list** if the monitor is still broadcasting its first readings.
3. Check for **Bluetooth sensor online** and the current temperature and humidity. The battery percentage appears when the monitor sends a battery broadcast.
4. Set **History interval** to choose how often the CYD saves the latest values. The monitor broadcasts on its own schedule, so its battery life is independent of this setting. The history table records humidity to the nearest whole percent and saves the most recently received battery percentage with each new reading.

The Bluetooth build listens for the original monitor's unencrypted MiBeacon broadcasts. The CYD shows Bluetooth RSSI in dBm. If readings stop, move the monitor closer and refresh the Bluetooth list.

## Zigbee setup

1. Power the FireBeetle over USB. The board creates a temporary Wi-Fi network named **Greenhouse-Proxy-XXXXXX**. Join it from your phone's Wi-Fi settings using **admin123**. Open the Wi-Fi sign-in prompt or visit **http://192.168.4.1/**, then select **Open settings**.
2. Save your 2.4 GHz home Wi-Fi details. Rejoin that Wi-Fi and open the `greenhouse-XXXXXX.local` address shown after saving. You can also find the FireBeetle IP in your router's device list or in the serial log.
3. Under **Settings → Aqara Zigbee sensor**, choose **Open pairing for two minutes**. Hold the Aqara button for about five seconds until the blue LED flashes, then release it. Give the button a short press if needed to keep the sensor awake while it pairs. [WSDCGQ11LM pairing instructions](https://www.zigbee2mqtt.io/devices/WSDCGQ11LM.html)
4. Open **History** and check for the latest temperature, humidity, pressure, battery, and report time. These fields populate as the Aqara sends them. The optional Pushover offline alert waits three hours without a temperature report.

The FireBeetle starts Zigbee after closing its setup hotspot. Once Zigbee starts, the proxy keeps receiving readings during a home Wi-Fi outage and retries the connection. If the home Wi-Fi credentials have changed, reset the FireBeetle and wait for its setup hotspot. The Wi-Fi and Zigbee links share one radio, so check that reports keep arriving while the dashboard is open. [ESP32-C6 radio coexistence](https://docs.espressif.com/projects/esp-idf/en/stable/esp32c6/api-guides/coexist.html)

### Pair and debug over USB

Open the FireBeetle's USB COM port in a serial terminal at **115200 baud** with a CR, LF, or CRLF line ending. Leave local echo off because the FireBeetle echoes your keystrokes. Send `ZIGBEE PAIR`, then wait for the message that joining is open. Hold the Aqara button until the blue LED flashes, then release it. Use `ZIGBEE STATUS` to check the coordinator and readings. The FireBeetle keeps Wi-Fi off until you send `ZIGBEE ONLINE` or reset it.

| USB command | Action |
| --- | --- |
| `ZIGBEE HELP` | List commands |
| `ZIGBEE PAIR` | Turn Wi-Fi off, start the coordinator if needed, and open Zigbee joining for two minutes |
| `ZIGBEE CANCEL` | Close the pairing window |
| `ZIGBEE STATUS` | Show Wi-Fi state, Zigbee channel, last reset reason, and live readings |
| `ZIGBEE TRACE ON` / `OFF` | Toggle serial logging for Zigbee frame headers, hex payloads, decoded attributes, and model requests |
| `ZIGBEE OFFLINE` | Turn Wi-Fi off and run the coordinator |
| `ZIGBEE ONLINE` | Reconnect using the saved home Wi-Fi settings so the dashboard is available |

## Dashboard, history, and alerts

- **History chart** lets you select **Temperature** or **Battery**, plus **Humidity** for Bluetooth and Zigbee and **Pressure** for Zigbee. Use a preset such as **Last 10 minutes**, **Last hour**, **Last 24 hours**, or **All history**. Drag across the chart or use the zoom buttons. The table follows the selected time range and zoom.
- The CYD keeps the latest **1,008** history records. At the default 10-minute interval, that is about seven days. The browser checks live readings about every two seconds and reloads the graph and table when history changes. History timestamps use the browser's local time zone and show seconds.
- Use **Clear history** below **Readings** and confirm to delete all saved readings. New readings resume on the configured schedule.
- Under **Temperature limits**, the low alarm triggers strictly below its limit and the high alarm strictly above its limit. **Temperature alarm LED** sets whether the CYD flashes, its color, brightness, and period. The default is a 200 ms red pulse at 10% brightness every 10 seconds during an out-of-range reading.
- Under **Pushover**, enter the application token and user or group key. Use **Send test notification** after the CYD's clock synchronizes. The optional offline alert waits three times the last acknowledged poll interval in ESP-NOW mode or five minutes without a fresh temperature in Bluetooth mode. [Pushover Message API](https://pushover.net/api)
- The CYD synchronizes its clock over NTP and displays Central European local time. In ESP-NOW mode, **Proxy RX** and **Sensor RX** show the signal measured at the two receivers. In Bluetooth mode, the screen shows the monitor's humidity and battery percentage alongside temperature and Bluetooth RSSI.

## Restore factory settings

| Board | Startup gesture |
| --- | --- |
| CYD | Release **RESET**. Within three seconds, press **BOOT** and hold it for about 2.5 seconds. |
| TTGO T-Display | Hold **S1** while pressing and releasing **RST**. Keep holding S1 for about 2.5 seconds during startup. |
| M5Stack Core2 sensor | Hold the right touch button **C** during startup for about 2.5 seconds. |

A reset restores **admin123** for setup Wi-Fi and **admin / admin** for web access. The CYD clears saved network settings, pairing or monitor selection, and notification settings. The history stays on the CYD until you use **Clear history**.

## Other board targets

| PlatformIO target | Role |
| --- | --- |
| `m5stack-core2` | M5Stack Core2 ESP-NOW proxy |
| `m5stack-core2-sensor` | M5Stack Core2 ESP-NOW sensor with DS18B20 data on Port A GPIO32 |
| `lms-esp32` | Headless LMS-ESP32 ESP-NOW sensor with DS18B20 data on GPIO14 |

The original Core2 Port A cable uses yellow for GPIO32, black for GND, and red for 5 V. Use 3.3 V from M-Bus pin 12 for a 3.3 V probe supply or pull-up. The original Core2 has a 5.1 kΩ pull-up from GPIO32 to 3.3 V. Check the wiring and pull-up on your board before attaching a probe module. [Core2 pinout](https://docs.m5stack.com/en/core/Core2) · [Core2 schematic](https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/644/CORE2_V1.0_SCH.pdf)

See the [implementation guide](IMPLEMENTATION.md) for flash layout, serial provisioning, data formats, and debugging.
