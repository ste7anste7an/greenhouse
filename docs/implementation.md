# Greenhouse firmware implementation guide

[README and installation instructions](setup.md) · [Original design notes](greenhouse-sensor-design.md)

This guide describes the firmware in this repository. The two CYD builds share a dashboard, display, settings store, history, and notification worker. Each build selects one source of temperature readings.

## Firmware and hardware

| PlatformIO target | Application | Board-specific behavior |
| --- | --- | --- |
| `cyd-proxy` | ESP-NOW gateway | CYD touchscreen, dual setup QR codes, ESP-NOW RSSI in both directions |
| `cyd-ble-proxy` | Bluetooth LE gateway | CYD touchscreen, proxy setup QR, Xiaomi monitor discovery and selection |
| `firebeetle-c6-zigbee-proxy` | Zigbee coordinator and gateway | Headless FireBeetle 2 ESP32-C6, Aqara commissioning and browser dashboard |
| `ttgo-t-display-sensor` | ESP-NOW sensor | DS18B20, ST7789 display, battery ADC, S1 wake |
| `ttgo-t-display-test` | ESP-NOW sensor test | The same TTGO transport and display with a constant 22.00 °C test reading |
| `m5stack-core2` | ESP-NOW gateway | M5Unified display and physical touch buttons for QR navigation |
| `m5stack-core2-sensor` | ESP-NOW sensor | DS18B20 on Core2 Port A, M5Unified status display |
| `lms-esp32` | ESP-NOW sensor | DS18B20 on GPIO14 and timed deep sleep |

[platformio.ini](../platformio.ini) uses the Arduino framework. The CYD, Core2, TTGO, and LMS environments pin the Espressif32 platform to `7.1.3`. The FireBeetle environment pins pioarduino `55.03.38-1` for Arduino 3.3.8 and native Zigbee coordinator support. Its source filter includes the shared settings and web login code, and `GREENHOUSE_ZIGBEE_SENSOR` selects the Zigbee gateway. The Bluetooth environment inherits the CYD target and adds `GREENHOUSE_BLE_SENSOR`. The simulated probe adds `GREENHOUSE_SIMULATED_PROBE`.

| Component | Signal or interface | Pin or implementation |
| --- | --- | --- |
| CYD ILI9341 | SPI3 | SCK 14, MOSI 13, MISO 12, CS 15, DC 2 |
| CYD display | Logical orientation and backlight | 320 × 240, rotation 3, GPIO27 backlight |
| CYD CST820 | I²C1 | SDA 33, SCL 32, address `0x15`, 100 kHz |
| CYD RGB LED | Common-anode PWM | Red 4, green 16, blue 17 |
| CYD reset gesture | BOOT input | GPIO0, sampled after the hardware reset |
| TTGO DS18B20 | 1-Wire data | GPIO27 |
| TTGO ST7789 | SPI2 | SCK 18, MOSI 19, CS 5, DC 16, RESET 23, backlight 4 |
| TTGO battery and S1 | Analog input and wake button | Board variant `VBAT`, divider enable GPIO14, S1 GPIO35 |
| Core2 DS18B20 | Port A data | GPIO32 |
| LMS-ESP32 DS18B20 | 1-Wire data | GPIO14 |

The [README](setup.md#wire-the-ttgo-probe) covers probe wiring, the pull-up, and board-specific setup. The BLE target is for the Xiaomi **LYWSDCGQ/01ZM**, advertised as **MJ_HT_V1**. The monitor supplies temperature, humidity, and battery data in its original MiBeacon broadcasts. [Xiaomi model specifications](https://www.mi.com/uk/mi-temperature-and-humidity-monitor/) · [MJ_HT_V1 model reference](https://esphome.io/components/sensor/xiaomi_ble/#lywsdcgq)

## Source map and runtime

| Source | Responsibility |
| --- | --- |
| [Gateway main](../src/gateway/main.cpp) | Board startup, network state, sensor source, settings handlers, alarm decisions, and display updates |
| [Gateway pages](../src/gateway/Pages.cpp) | HTML, CSS, and JavaScript for the settings page and live history dashboard |
| [CYD display driver](../src/gateway/CydDisplay.cpp) | LovyanGFX panel and backlight setup, CST820 touch sampling, and coordinate conversion |
| [Bluetooth adapter](../src/gateway/BleThermometers.cpp) | BLE startup, GAP callbacks, MiBeacon decoding, and discovery cache |
| [Zigbee adapter](../src/gateway/ZigbeeThermometer.cpp) | ESP32-C6 coordinator, timed commissioning, Aqara attribute decoding, and measurement queue |
| [History](../src/gateway/History.cpp) | LittleFS mounting, on-flash records, memory ring, and history clearing |
| [Pushover worker](../src/gateway/Pushover.cpp) | Queued HTTPS requests and delivery results |
| [Sensor main](../src/sensor/main.cpp) | Probe conversion, sampling, radio delivery, retries, sensor display, and sleep |
| [Sensor setup portal](../src/sensor/SetupPortal.cpp) | Temporary setup Wi-Fi, web forms, and pairing initiation on the sensor |
| [Secure radio](../src/shared/SecureRadio.cpp) | ESP-NOW datagram transport, Mbed TLS DTLS sessions, and RSSI |
| [Pairing](../src/shared/PairingSetup.cpp) | Password-authenticated enrollment and staged pairing |
| [Radio settings](../src/shared/RadioSettings.cpp) | Preferences storage, startup defaults, and USB maintenance commands |
| [Setup Wi-Fi](../src/shared/SetupWifi.cpp) / [Web login](../src/shared/WebLogin.cpp) | Network names, QR contents, portal redirects, and shared authentication |

The gateway runs Arduino `setup()` and `loop()`. Setup initializes display and radio hardware, opens Preferences and history, starts the notification worker and web server, and starts the network connection. The loop services Wi-Fi, the chosen sensor source, web requests, notifications, and the display. The source selection is a build flag.

- ESP-NOW callbacks pass received frames to bounded FreeRTOS queues. The Arduino task performs session processing, writes history, and sends application replies.
- The Bluetooth GAP callback updates an eight-device discovery cache. A critical section protects this cache and snapshots handed to the Arduino task. `serviceBle()` decides when to log a reading.
- Web handlers and history updates run in the same Arduino task. The clear request and sampling operation share this execution order.
- The Pushover worker runs in a separate FreeRTOS task so an HTTPS request can run while the gateway continues serving the display and dashboard.

### FireBeetle Zigbee runtime

The FireBeetle closes its setup access point before starting an ESP Zigbee SDK coordinator on the internal IEEE 802.15.4 radio. A new network starts on Zigbee channel 25 if the home Wi-Fi channel is 1–6, or Zigbee channel 11 otherwise. The stack restores the existing network on later boots and holds Zigbee data in `zb_storage` and `zb_fct` on the [FireBeetle partition map](../partitions/firebeetle-c6-zigbee.csv). The gateway saves Wi-Fi and application settings in `ghsettings`, serves HTTP over station Wi-Fi, and advertises the same hostname via mDNS.

Joining opens for two minutes when a settings form submits a valid CSRF token to `/settings/zigbee`. The coordinator logs permit-join changes and device announcements. From endpoint 1 it reads the Basic cluster model identifier or accepts it in a report. It retries the model request for a newly announced sensor and buffers readings while identifying it. On `lumi.weather`, the gateway stores the source IEEE address in Preferences and closes joining. Subsequent reports are matched by IEEE address, which remains valid if the sensor changes its Zigbee short address.

The adapter receives Zigbee APS indications and decodes ZCL attribute reports and read responses. It recognizes the temperature, humidity, pressure, and power clusters and the Aqara Basic cluster `0xff01` payload. The latter can carry battery millivolts and measurements. The firmware estimates battery percentage from 2,850–3,000 mV when only voltage is reported. The Zigbee task passes a snapshot to the Arduino loop through a one-entry FreeRTOS queue. Flash writes, web requests, and temperature threshold updates run in the Arduino loop. [WSDCGQ11LM reports](https://github.com/Frans-Willem/AqaraHub/blob/master/documentation/devices/lumi.weather.md)

The browser polls live values independently of flash logging. The gateway waits briefly for related frames and saves a changed snapshot at most once per configured history interval. The FireBeetle's 28-byte history record includes humidity in hundredths of % RH and pressure in tenths of hPa. The browser displays the last report time and the link quality indicator from the incoming Zigbee frame.

The FireBeetle routes its USB commands through the shared serial line reader with input echo enabled. It masks arguments to commands that accept credentials and handles CR, LF, and CRLF as line endings. `ZIGBEE PAIR` and `ZIGBEE OFFLINE` stop the setup hotspot and Wi-Fi station, then start the coordinator if needed. The Arduino loop opens a pending pairing window when the Zigbee task reports that it is ready. `ZIGBEE ONLINE` restarts Wi-Fi using the application settings. Diagnostic traces show the frame header followed by the hex bytes of the Zigbee application payload and also report decoded attribute IDs.

## Network and provisioning

### CYD Wi-Fi and captive setup

`connectWifi()` uses the network stored in NVS and starts a station connection. `serviceWifi()` gives a connection attempt 15 seconds, opens the setup access point after a failure, and retries the home network every 60 seconds. A successful connection shuts down the setup DNS server and access point, starts NTP, and prints the LAN address and channel to USB serial.

`SetupWifi` stores an installation name and a setup password. The default installation name is `Greenhouse-` followed by the last six hex digits of the gateway station MAC. Its proxy setup network is `Greenhouse-Proxy-XXXXXX`. An ESP-NOW sensor with a shared profile uses the matching `Greenhouse-Sensor-XXXXXX`. A fresh sensor uses the suffix from its own station MAC.

The setup password defaults to `admin123`. `setupWifiQr()` builds a phone-friendly Wi-Fi QR payload and escapes separators in the password. The setup DNS server answers with the access point address, and the portal directs the browser to `http://192.168.4.1/`. The QR joins the network. The sign-in prompt or the address on the screen opens the portal. In ESP-NOW mode an authenticated live ACK can carry the shared setup profile to the TTGO.

### Authentication and forms

The captive landing page provides a link to settings. The FireBeetle and both CYD builds serve configuration, history, and the dashboard without a web login. They check CSRF tokens on settings changes. The TTGO uses the shared HTTP Digest helper in [WebLogin.cpp](../src/shared/WebLogin.cpp), with username `admin` and default web password `admin`.

| Credential | Used for | Format |
| --- | --- | --- |
| Setup Wi-Fi password | Joining a board's setup network | 8–32 printable characters |
| Web password | Signing in to the local dashboard or sensor portal | `admin` for the default, or 8–64 printable characters |
| Pairing password | Authorizing a new ESP-NOW pairing | 6–64 printable characters |

Web forms carry a random CSRF token. The gateway generates it at boot. The sensor portal generates one when it starts each portal session. Mutation handlers check the token, and the CYD and TTGO also authenticate the request. The browser service listens on local HTTP port 80. The separate Pushover worker uses HTTPS and the ESP-IDF root certificate bundle.

### TTGO setup window

On a cold start, `startSensor()` checks the startup button and accepts serial maintenance commands for up to 3.5 seconds. An unpaired sensor, a startup setup gesture, or a setup command starts `runSensorSetup()`. The portal runs for up to five minutes on Wi-Fi channel 1, with one client allowed. Its `/save` form stores the fallback interval, replies to the browser, and shuts down the access point before attempting ESP-NOW enrollment. A failed pairing attempt can reopen the portal within the same setup window. The sensor resumes its measurement cycle when setup finishes.

## ESP-NOW data path

### Enrollment and on-air transport

[PairingSetup.cpp](../src/shared/PairingSetup.cpp) controls enrollment. The gateway opens a five-minute window through **Sensor pairing**. The sensor searches channels beginning with its preferred channel. `Find` and `Ready` establish the channel and target. `Start` and `Reply` run CPace. `Confirm` and `Saved` confirm the peer and persistence. Enrollment uses the [vendored CPace library](../lib/CPace/README.md) and stores a derived 32-byte radio credential together with the station MAC.

The TTGO stages the new pairing before sending its confirmation. It can promote the staged pairing after receiving the saved receipt or after succeeding with its first authenticated reading. This preserves a recovery path when the final pairing receipt is lost. During normal measurement, the sensor tries the staged pairing before its previous pairing.

Normal traffic uses DTLS 1.2 with Mbed TLS and an ephemeral ECDHE-PSK configuration. The gateway acts as the DTLS server. `SecureRadio` sends each DTLS datagram as an ESP-NOW unicast frame and handles receive queuing. The serial PSK provisioning path can also use authenticated discovery to resolve the peer address. [Message structures](../include/Greenhouse.h) · [Radio transport implementation](../src/shared/SecureRadio.cpp)

### Reading and ACK cycle

The sensor tries its remembered channel first. If that path fails, it can search channels 1–13. A continuing outage limits full searches to roughly five-minute intervals. The gateway uses the channel selected by its home access point when it is on the home network. On the first failed cold-start reading, the sensor can make two startup retries at up to 20-second spacing. Successful replies update the interval, remembered channel, and link status.

| Application message | Encoding | Purpose |
| --- | --- | --- |
| `gh::Data` | 20-byte packed structure | Header, measurement flags, temperature in hundredths of °C, battery in mV, age in seconds |
| `gh::Ack` | 18-byte packed structure | Matching session and sequence, gateway channel, configured interval, and current Unix time |
| `gh::AckWithSetupWifi` | 69-byte packed structure | ACK with the 51-byte shared setup profile for a requesting live sample |
| Extended ACK RSSI | One signed byte appended to the applicable ACK | Gateway's receive RSSI for a requesting live sample |
| `gh::LinkSignal` | 12-byte packed structure | Sensor's RSSI when receiving the gateway reply |

The shared header is 11 bytes and contains the protocol identifiers, boot session, and sequence number. `ageSeconds == 0` marks a live sample. For an older buffered reading, the gateway subtracts its age from the receive time and validates the age against the 24-hour limit. The `ProbeOk` flag determines whether the temperature is a valid probe reading or the `-32768` missing-probe value.

`processReading()` finds existing entries by sensor session and sequence. A new measurement gets an ACK after a successful history write. A retransmission of a matching entry gets an ACK through the same response path. This makes application-level delivery independent of the lower-level ESP-NOW send callback. The sensor sends the live sample first, then drains buffered samples oldest first. Entries leave the backlog after their application ACK. The 24-slot RTC backlog drops its oldest entry when it fills.

RSSI comes from the Wi-Fi receive metadata attached to matching management frames. **Proxy RX** is measured at the gateway. **Sensor RX** is measured at the TTGO and returned in `LinkSignal`. Unknown RSSI is represented by 0 internally and a dash on the display.

### Probe, battery, and sleep

[Sensor main](../src/sensor/main.cpp) checks for a DS18B20 family address, starts an 11-bit conversion with the DallasTemperature library, waits for completion, and converts the result to hundredths of °C. Missing devices or out-of-range values produce the missing-probe sentinel. The test target substitutes a constant and identifies that measurement as simulated in the UI and serial output.

The TTGO enables its battery divider for 25 ms, averages eight calibrated ADC reads, and doubles the result to recover the battery voltage. Measurements from 2,500 to 4,500 mV are stored as voltage. The USB charger can affect the terminal measurement. [TTGO hardware schematic](https://github.com/Xinyuan-LilyGO/TTGO-T-Display/blob/master/T-Display.pdf)

The TTGO tracks its sample deadline independently from the display deadline. It uses light sleep with a timer for the next measurement and a GPIO wake trigger for S1. The ten-second screen timer switches off the backlight even while a radio attempt is running. The sensor RTC state holds the session, sequence, channel, interval, and backlog. Core2 sensor builds use timed light sleep. The headless LMS build uses timed deep sleep and its RTC state.

## Bluetooth data path

### ESP32 controller startup

[The Bluetooth adapter](../src/gateway/BleThermometers.cpp) configures Bluedroid and registers an ESP-IDF GAP callback for continuous passive scanning. Three startup choices matter on the CYD.

1. `btInUse()` tells the Arduino core to preserve Bluetooth controller memory.
2. The controller runs in explicit BLE mode from initialization through enable. Classic Bluetooth controller memory can be released before starting it.
3. The CYD uses `WIFI_PS_MIN_MODEM` for coexistence while Bluetooth and Wi-Fi share the radio. The gateway applies the same power-save mode when home Wi-Fi reconnects.

The scan callback reports whether scanning started and handles advertising reports. Setup and dashboard pages continue over Wi-Fi while the receiver listens for the monitor. [Arduino ESP32 Bluetooth documentation](https://docs.espressif.com/projects/arduino-esp32/en/latest/api_reference/ble.html) · [ESP-IDF Wi-Fi power saving](https://docs.espressif.com/projects/esp-idf/en/v4.4.8/esp32/api-guides/wifi.html#wifi-power-saving-mode)

### From an advertisement to a reading

`readBleAdvertisement()` walks the advertising data elements and checks their declared lengths. It looks for 16-bit service data `0x16` with Xiaomi's `0xFE95` service UUID and product ID `0x01AA`. Encrypted frames can appear in the discovery list with a visible status. The measurement decoder accepts the monitor's unencrypted MiBeacon data objects.

| Object | Payload | Conversion |
| --- | --- | --- |
| `0x1004` | Two little-endian bytes of signed temperature | 0.1 °C to hundredths of °C |
| `0x1006` | Two little-endian bytes of humidity | 0.1% RH to hundredths of % RH |
| `0x100D` | Temperature followed by humidity | Apply both conversions |
| `0x100A` | One byte, 0–100 | Battery percentage |

The decoder keeps track of valid values by advertiser address. The cache keeps temperature and humidity timestamps separately, updates RSSI from each recognized advertisement, and retains the most recently advertised battery percentage. The selected monitor is protected from eviction when the discovery table fills. **Settings → Bluetooth sensor** lists recent devices by address and RSSI. The selected address is stored in the gateway's settings.

`serviceBle()` reads a snapshot for the selected address. It uses the latest fresh temperature for display and alarms, and appends the first valid reading followed by snapshots at **History interval**. This changes how often the CYD writes history. The monitor controls its own measurement and broadcast cadence, so its battery life is independent of the CYD's history interval. A temperature that has gone five minutes without an update marks the monitor offline. Humidity has its own five-minute freshness check. The history record rounds humidity to a whole percent and saves a battery percentage once the monitor supplies one.

## Flash, settings, and history

### CYD flash partitions

Both CYD builds use [cyd-proxy.csv](../partitions/cyd-proxy.csv). The 4 MiB target uses a 2 MiB factory application partition.

| Partition | Offset | Size | Purpose |
| --- | --- | --- | --- |
| `nvs` | `0x9000` | `0x5000` (20 KiB) | Framework NVS |
| `factory` | `0x10000` | `0x200000` (2 MiB) | CYD application image |
| `ghsettings` | `0x250000` | `0x5000` (20 KiB) | Gateway application settings and radio settings |
| `ghhistory` | `0x255000` | `0x60000` (384 KiB) | LittleFS history volume |

The Core2 proxy has its own [partition table](../partitions/core2-gateway.csv). The TTGO and LMS targets use [gateway.csv](../partitions/gateway.csv) and default NVS for sensor settings. On a CYD with the matching table already installed, updating the application preserves the settings and history partitions. Use the PlatformIO target for the board and keep the partition table matched to that target when installing it on a fresh board.

### Preferences namespaces and reset

| Namespace | Data |
| --- | --- |
| `greenhouse` | Home Wi-Fi and Pushover configuration blob `config`, web login override, `alarmLed`, and Bluetooth address `bleSensor` |
| `ghradio` | Active pairing `pair`, staged pairing `pending`, `interval`, `channel`, shared setup profile `setupQr`, and sensor web and setup credentials |
| `ghreset` | Pending CYD factory-reset marker |

Gateway Preferences use `ghsettings`. Sensor Preferences use the default NVS partition. The CYD shares its interval key across builds. It represents the acknowledged poll interval in ESP-NOW mode and the recording interval in Bluetooth mode. The gateway loader also accepts the earlier settings blob that ended before the upper temperature limit and initializes the upper limit for that layout. The LED settings and Bluetooth address use independent keys.

The CYD's physical reset gesture creates a pending marker, clears both application settings namespaces, and clears the marker when complete. Startup can finish a pending reset. The history volume has a separate lifecycle. `RadioSettings::resetToDefaults()` uses a marker in `ghradio` so a reset interrupted during the group of key removals can resume.

### Binary history

[History.cpp](../src/gateway/History.cpp) mounts the existing LittleFS history volume and formats an erased volume on first use. Record writes use `fwrite`, `fflush`, and `fsync`. At 1,008 records in `/current.bin`, the code rotates it to `/previous.bin` and starts a new current file. The BLE build reads history directly from flash to free about 24 KB of internal RAM for HTTPS. The other builds cache records in a ring, trying PSRAM first and then the regular heap. Both paths expose the latest 1,008 entries. A partial trailing record is skipped and a subsequent write replaces it.

[History.h](../src/gateway/History.h) defines a **24-byte** `Reading` shared by both builds.

| Field | Type and encoding |
| --- | --- |
| `nodeSession`, `gatewaySession` | 32-bit boot identifiers. Bluetooth snapshots use the gateway boot identifier for both. |
| `timestamp`, `sampleUptime` | Unix seconds when known and signed uptime seconds for timestamp reconstruction |
| `sequence` | 16-bit sample counter |
| `probe` | Signed 16-bit temperature in hundredths of °C |
| `batteryMv` | Voltage in mV. A zero value represents unavailable voltage. |
| `flags` | Bit 0 retains the original live-reading flag. Bits 1–7 encode Bluetooth battery percentage plus one. Zero in those bits means missing battery percentage. |
| `humidityPlusOne` | Rounded whole % RH plus one. Zero means missing humidity. |

The battery encoding preserves the original 24-byte layout and leaves existing voltage and humidity fields usable. An older sample can therefore have temperature and humidity with an empty battery percentage. A genuine 0% battery reading is distinct from an unknown battery reading. The BLE gateway writes the percentage from the latest received battery advertisement into new snapshots. The ESP-NOW gateway continues recording TTGO battery voltage.

**Clear history** sends a POST with a CSRF token after a browser confirmation. `History::clear()` creates `/clear.pending`, empties the memory ring, removes both log files, and removes the marker. Startup or a later write can finish an interrupted clear. The live sample and monitoring continue through the clear operation, and subsequent readings are recorded on schedule.

### Clock and timestamps

The gateway starts NTP after joining Wi-Fi. The CYD uses the Central European timezone rule in `main.cpp`, including daylight-saving changes. The history API returns epoch seconds. The browser formats dates and hours, minutes, and seconds using its local timezone.

While time is unset, readings are stored with uptime. If the gateway obtains a valid clock in the same boot session, `readingTime()` uses the stored uptime and current clock to reconstruct the timestamp. A reading with an unresolved clock uses timestamp 0. The table shows it as **Time unavailable**. The chart and relative time ranges use dated samples.

## Browser dashboard and web routes

The gateway streams an embedded dashboard from [Pages.cpp](../src/gateway/Pages.cpp), including the stylesheet and JavaScript. The browser loads `/api/history` once, then checks the smaller `/api/status` response about every two seconds. Live readings update on each check. It fetches history again when the gateway restarts, saved readings change, or the clock becomes available to resolve earlier timestamps. **Temperature**, **Humidity**, and **Battery** use a shared canvas renderer with the active measurement's units. The ESP-NOW dashboard offers battery voltage. On the Bluetooth dashboard, the battery plot uses percentage and the table can still display older TTGO voltage entries.

The presets calculate a time range relative to the browser clock, or show **All history**. Dragging across the plot or using the zoom buttons selects a narrower absolute time window. The table follows the time selection and zoom. The selected zoom is retained during automatic refresh. The renderer breaks a line across missing values and sampling gaps exceeding three configured intervals. The **Clear history** button applies to all stored readings regardless of the current time selection.

On the Bluetooth proxy and TTGO Wi-Fi sensor, history saves the device's Wi-Fi signal strength in dBm alongside each sample. The history table and measurement selector show this separately from BLE signal strength. With `wifiRssiHistory` enabled, `/api/history` includes BLE RSSI at row index 7 and Wi-Fi RSSI at row index 8. Older rows and samples taken without a Wi-Fi connection show a dash for Wi-Fi signal strength.

| Method and path | Handler and purpose |
| --- | --- |
| `GET /` | Setup landing page on the access point, dashboard on home Wi-Fi |
| `GET /history` | Authenticated dashboard |
| `GET /api/status` | Authenticated live readings, sensor state, and history version |
| `GET /api/history` | State and readings streamed in JSON chunks. Includes the clear-history form token in `X-CSRF-Token`. |
| `GET /settings` | Authenticated configuration forms |
| `POST /history/clear` | Validates the CSRF token, clears the history, and redirects to `/history` |
| `POST /settings/wifi`, `/settings/setup-wifi`, `/settings/password` | Home network, setup network password, and web login |
| `POST /settings/sampling`, `/settings/temperature`, `/settings/alarm-led` | Recording cadence, temperature limits, and CYD LED configuration |
| `POST /settings/pushover`, `/settings/test` | Notification settings and queued test notification |
| `POST /settings/radio` | ESP-NOW pairing window on the ESP-NOW gateway |
| `POST /settings/bluetooth` | Monitor selection on the BLE gateway |

The sensor setup portal has its own `GET /`, `GET /settings`, `POST /save`, and `POST /password` routes.

### History API schema

Both endpoints return `sensor`, `alarm`, `storage`, `clock`, `latest`, `batteryMv`, `interval`, and `historyVersion`. The history endpoint adds `rows`. `historyVersion` combines the gateway boot identifier with an in-memory revision that changes when records are added or cleared. The Bluetooth build also returns `bluetooth: true`, `humidity` in hundredths of % RH, and `batteryPercent`. The latest values use `null` when unavailable, with the probe error sentinel and zero voltage as applicable.

```text
ESP-NOW row   [unix_seconds, temperature_c_x100, battery_mv]
Bluetooth row [unix_seconds, temperature_c_x100, battery_mv, humidity_percent, battery_percent, null, null, rssi_dbm]
```

Rows are streamed oldest to newest. A timestamp of 0 means unresolved time. A temperature of `-32768` marks an unavailable probe reading. Missing row humidity and battery percentages use `-1`. Bluetooth rows can include earlier ESP-NOW voltage readings from the shared history. The sixth and seventh Bluetooth row entries are reserved for the Zigbee fields used by the shared dashboard. Missing RSSI, including readings saved before RSSI recording was added, uses `null`. For example, `[1704067200, 2260, 0, 51, 87, null, null, -68]` represents 22.60 °C, 51% RH, 87% battery, and −68 dBm.

## Alarms, display, and notifications

The gateway tracks the last valid temperature and separate low, high, and offline alarm states. The default limits are 2.00 °C and 35.00 °C. The settings form validates ranges and requires the lower limit to be below the upper limit. The low alarm tests `temperature < lowerLimit` and the high alarm tests `temperature > upperLimit`. ESP-NOW mode uses three times the last acknowledged poll interval for the offline threshold, starting with the saved gateway interval. Bluetooth mode uses five minutes without a fresh temperature.

The **Temperature limits** checkboxes control the temperature notification arms. **Temperature alarm LED** configures the CYD's physical indication. The LED uses the current valid out-of-range reading independently of the notification settings. The CYD uses inverted PWM on the common-anode RGB channels, an LEDC timer bank distinct from the LCD backlight, and the ESP-IDF fade service for duty updates. `serviceTemperatureLed()` starts each configured pulse. An ESP timer ends it after 200 ms, including when a web request is in progress. Brightness is 1–100%, period is 1–3,600 seconds, and the color field is RGB. The title bar also highlights an out-of-range temperature on the CYD screen.

The ILI9341 driver uses LovyanGFX. `readTap()` polls the CST820 separately over I²C. It converts the portrait touch coordinates to the rotated display coordinates and debounces repeated events. The CYD uses a dirty-row status redraw and turns its backlight off after ten seconds. The first tap wakes the screen. On a QR screen the full-width **Back** footer returns to the dashboard.

The [Pushover worker](../src/gateway/Pushover.cpp) takes a job through a one-entry queue, URL-encodes the credentials and message, and posts to the Pushover HTTPS endpoint with an 8-second HTTP timeout. The gateway queues eligible test notifications and alarm transitions once it has Wi-Fi, a usable clock, and both credentials. HTTP 200 confirms delivery. Transient errors are retried after one minute. HTTP client-side errors wait an hour. Each queued job carries a configuration version so results from before a settings change are discarded. [Pushover Message API](https://pushover.net/api)

## Build, deployment, and verification

### Build and load a target

Use the PlatformIO terminal with the commands in the [README](setup.md#build-and-upload). The two CYD builds use the same compatible layout. The serial monitor runs at 115200 baud. On Windows, identify ports with `pio device list` and release any serial monitor that still holds the upload port. A normal CYD flash uses **BOOT held while tapping RESET** to enter download mode. The settings reset gesture presses **BOOT after releasing RESET** and is handled by the running application.

The optional [USB maintenance tool](../tools/pair-radio.py) configures ESP-NOW credentials or the sensor's fallback interval over serial. It uses Python with `pyserial` (included in the PlatformIO virtual environment). Use the serial ports of the corresponding boards.

```powershell
& "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" .\tools\pair-radio.py --gateway COM13 --sensor COM14
& "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" .\tools\pair-radio.py --sensor COM14 --interval 120
```

The first command provisions an automatically generated shared key. Add `--custom-secret` to supply a 64-digit hexadecimal key. A fallback interval can also be saved from the sensor's setup page.

### Bench checks

1. **ESP-NOW.** Build `cyd-proxy` and `ttgo-t-display-sensor`. Pair the boards and confirm that the first live sample shows a temperature and reaches history. Change the poll interval, then confirm the next ACK applies it. Temporarily remove the gateway from the link and check queued readings after reconnection.
2. **Bluetooth.** Build `cyd-ble-proxy` and select the Xiaomi monitor. Compare live temperature and humidity against the monitor. Once the device advertises battery percentage, confirm the next logged row includes it. Check the same values through `/api/history`.
3. **Dashboard.** Verify all three Bluetooth chart measurements, use a short time preset, drag to zoom, reset zoom, and verify that the table follows the view. Check the battery column with both a historic voltage reading and a Bluetooth percentage when the shared history has both.
4. **History and restart.** Confirm the saved record count through an application restart. Exercise **Clear history** on a test log, check that the portal returns to an empty history, then verify a new reading can be saved. For storage changes, exercise a partially completed clear and confirm the pending marker is handled at startup.
5. **Status and alarms.** Check the CYD display timeout and touch wake. Set a test limit using bench data and verify the header and configured LED. Use **Send test notification** to check Pushover when the clock and credentials are available.

### Troubleshooting by subsystem

| Symptom | Where to check |
| --- | --- |
| CYD USB upload fails | Verify the COM port, close its monitor, and enter download mode with BOOT and RESET. |
| Dashboard IP changed or is unavailable | Read the CYD screen or serial line beginning `Gateway:`. Join its setup Wi-Fi if the home connection failed. |
| TTGO shows **Unpaired** or the gateway times out | Open a fresh pairing window, enter the same pairing password, and check the home Wi-Fi channel and the channel shown by the TTGO. |
| TTGO reports **No valid address** | Verify probe power, ground, GPIO27, and the data pull-up. The startup serial message reports bus idle level and presence detection. |
| Bluetooth list stays empty | Confirm the round LYWSDCGQ/01ZM model, keep it near the CYD, and refresh the list. A scan initialization failure also appears in setup or the USB startup log. |
| Live humidity or battery is temporarily blank | Inspect `/api/history` and wait for the corresponding monitor broadcast. The monitor's temperature, humidity, and battery can arrive in separate frames. |
| History graph is empty for a selected period | Confirm the chart metric, choose **All history**, and check for valid timestamps and readings in the table. The chart uses dated values. |
| History storage unavailable | Check that the selected target matches the board's partition table. The startup log reports how many records loaded. Preserve the existing history partition when investigating a reused device. |
| Pushover test stays pending | Verify the CYD has joined home Wi-Fi, has network time, and has both Pushover keys. The Settings page shows the latest delivery result. |

When extending a reading format, keep the radio packet and on-flash record size assertions in view. Check both CYD builds whenever you change common gateway, storage, display, or web code.
