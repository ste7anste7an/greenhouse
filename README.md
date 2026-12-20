# Greenhouse temperature monitor

This PlatformIO project implements the two-board setup from [the greenhouse design notes](greenhouse-sensor-design.md).

| Environment | Board | Role |
| --- | --- | --- |
| `lms-esp32` | ESP32-PICO-D4 with at least 4 MB flash | Reads a DS18B20 on GPIO14 and sends it over ESP-NOW. The default sampling interval is 10 minutes. |
| `m5stack-core2` | M5Stack Core2 | Joins home Wi-Fi, receives and stores the readings, displays monitoring values, serves the web dashboard, and sends Pushover notifications. |

The Core2 screen shows the gateway's IP address, home Wi-Fi signal and channel, latest probe temperature, sensor status, and saved reading count. **Core2 RX** shows the ESP-NOW signal the gateway receives from the sensor. **Sensor RX** shows the signal the sensor receives from the gateway. Both are in dBm. The clock synchronizes over NTP when the Core2 connects to Wi-Fi and displays Central European local time for metropolitan France and the Netherlands, including summer time. The screen also shows the setup network name, address, and Wi-Fi key when setup Wi-Fi is active.

## Wire the probe

Wire the DS18B20 in three-wire mode to the **LMS-ESP32**. Identify the probe wires from the probe's pinout. [ESP32 GPIO reference](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-reference/peripherals/gpio.html)

| Connection | Wire to |
| --- | --- |
| DS18B20 DQ | **GPIO14** |
| DS18B20 VDD | LMS-ESP32 **3.3 V** |
| DS18B20 GND | LMS-ESP32 **GND** |

Connect a **4.7 kΩ** pull-up between **DQ** and **3.3 V**. [DS18B20 datasheet](https://www.analog.com/media/en/technical-documentation/data-sheets/ds18b20.pdf)

## Build and upload

1. Open this folder in PlatformIO and build both targets with `pio run`. Use the PlatformIO terminal for the commands below. Run `pio device list` to identify each USB serial port.
2. With the correct board connected, replace `COMx` with that board's port and upload its target.

   ```powershell
   pio run -e m5stack-core2 -t upload --upload-port COMx
   pio run -e lms-esp32 -t upload --upload-port COMx
   ```

The installed LMS-ESP32 has a unique setup Wi-Fi password. When preparing a fresh board, set its setup password once over trusted USB with `APKEY <password>` at 115200 baud in the first 3.5 seconds after reset. Use a randomly generated password of 12 to 63 characters. Keep that value with the board for phone setup.

## Pair from a phone

1. Open the Core2 dashboard, sign in, and go to **Settings → Sensor pairing**. Enter a password of 6 to 64 printable characters or select **Generate password**. Copy it and select **Start pairing**. The pairing window stays open for five minutes.
2. Reset the LMS-ESP32 and join its **Greenhouse-Sensor-XXXXXX** Wi-Fi with its unique Wi-Fi key. It opens setup automatically until paired. To reopen setup on a paired sensor, release **Reset**, wait about one second, and hold **BOOT** for half a second.
3. Open **http://192.168.4.1/** on the phone while connected to the sensor. Sign in as **admin** with the initial web password **admin** or your saved login password. Paste the same pairing password, choose the sensor's fallback interval, and select **Save and start measuring**. Setup Wi-Fi closes while the sensor pairs over ESP-NOW. Check **Settings → Sensor pairing** on the Core2 for the result. If pairing fails, reconnect to the sensor's setup Wi-Fi and retry.
4. On an ordinary reset or power-up, the sensor measures on its own and applies the gateway's current interval from the authenticated reply. If the gateway is still starting, the sensor retries twice within about 20 seconds each, then uses its saved fallback interval.

The boards use the setup password during a CPace password-authenticated exchange and save the resulting 32-byte radio key. Subsequent readings and interval replies use Mbed TLS DTLS 1.2 with ephemeral elliptic-curve Diffie–Hellman. [CPace implementation](lib/CPace/README.md) [ESP-IDF Mbed TLS documentation](https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-reference/protocols/mbedtls.html)

The optional USB maintenance tool can also install a 32-byte radio key directly or set the sensor's fallback interval.

   ```powershell
   & "$env:USERPROFILE\.platformio\penv\Scripts\python.exe" .\tools\pair-radio.py --gateway COM11 --sensor COM10
   ```

Use `--custom-secret` to enter an existing radio key as 64 hex digits or `--sensor COM10 --interval 120` to set the sensor's fallback interval to two minutes.

## Configure the gateway

1. Join the `Greenhouse-XXXXXX` Wi-Fi network using the Wi-Fi key on the Core2 screen. Open **http://192.168.4.1/** and sign in as **admin** with the initial web password **admin** or your saved login password.
2. Open **Settings**, enter the SSID and password of your **2.4 GHz** home network, and save. After the Core2 joins, it turns off its setup network and displays its new IP address. Switch your phone back to your home Wi-Fi and open that address. Use your saved login password or the original Core2 Wi-Fi key as the initial password on your home network. The setup network returns if the Core2 loses its Wi-Fi connection.
3. Use **Login → Change login password** on either board's web page to save an 8- to 64-character password. Enter **admin** to restore the initial setup login. The Core2 then uses its original Wi-Fi key for its home-network login. The username is **admin** on both boards.
3. In **Settings → Sampling**, choose an interval from **10 to 3,600 seconds**. The sensor applies it after its next acknowledged reading and remembers it across deep sleep. The sensor uses its configured startup interval after a reset until it reaches the gateway.
4. In **Settings**, enter the Pushover **application API token** and **user or group key**, then save. Select **Show saved Pushover keys** to inspect either saved value. Once the gateway synchronizes its clock over the internet, select **Send test notification**. Use **Refresh notification status** to check the result. Optionally enable a sensor-offline alert after three sampling intervals and a temperature threshold for frost alerts. [Pushover Message API](https://pushover.net/api)
5. Reset the LMS-ESP32 for an immediate reading. It prints delivery status over serial, then enters deep sleep. Check the temperature on the Core2 screen or open the dashboard for the graph and table.

## Operation

- Both radios use the Netherlands 2.4 GHz channel range, 1–13. The sensor remembers the gateway's channel, searches if it loses contact, and buffers up to 24 readings across deep sleep. During a continuing outage it repeats the full channel search about once an hour.
- The gateway keeps the latest 1,008 received readings in flash, about seven days at the normal cadence. It acknowledges a reading after writing it and uses the sensor's boot session and sequence number to recognize retries. Readings received before the gateway obtains network time appear in the table once received and gain timestamps if time synchronizes during the same gateway boot.
- The dashboard refreshes every 30 seconds. It uses the browser's local time zone and runs entirely on the gateway. The dashboard and settings use local HTTP with Digest authentication. Pushover requests use verified HTTPS.

The Core2 uses dedicated `ghsettings` and `ghhistory` flash partitions. On first boot it initializes erased partitions. If a reused gateway reports `Could not open history storage`, check whether previous firmware left data at the [history partition's address](partitions/core2-gateway.csv) before reinitializing that region.
