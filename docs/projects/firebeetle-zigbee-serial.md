# FireBeetle Zigbee serial reader

The FireBeetle 2 ESP32-C6 v1.0 forms a Zigbee network and prints standard temperature and humidity measurements over its USB-C serial port. It uses the thermostat coordinator approach from the [AndroidCrypto tutorial](https://medium.com/@androidcrypto/how-to-use-an-esp32-c6-as-zigbee-coordinator-or-end-device-for-a-thermometer-or-thermostat-b91fca418849) and the [Arduino ZigbeeThermostat endpoint](https://docs.espressif.com/projects/arduino-esp32/en/latest/libraries/zigbee/ep_thermostat.html).

## Build and upload

Run these commands from the greenhouse repository root. Replace the example port with your FireBeetle USB serial port.

```sh
pio run -d projects/firebeetle-zigbee-serial
pio run -d projects/firebeetle-zigbee-serial -t upload --upload-port /dev/cu.usbmodem123
pio device monitor -d projects/firebeetle-zigbee-serial --port /dev/cu.usbmodem123
```

Serial is configured for **115200 baud** over native USB. If the board needs manual download mode, hold BOOT, tap RST, then release BOOT. [DFRobot FireBeetle setup guide](https://wiki.dfrobot.com/dfr1075/docs/20703)

For a fresh installation with esptool, the [combined firmware image](../../projects/firebeetle-zigbee-serial/firmware/firebeetle-zigbee-serial.bin) goes at flash offset `0x0`. Use the PlatformIO upload command for updates that should preserve stored Zigbee state.

## Pair and read

1. Type `pair` followed by Enter in the serial monitor, or press BOOT after the firmware starts.
2. Put the thermometer into pairing mode during the two-minute window. A thermometer paired to another coordinator must leave that network before it can join this one.
3. Wait for the thermometer to report, or type `read` to request temperature and humidity. Battery-powered devices can stay asleep until their next wakeup.

Use `status` to check binding, `close` to close the pairing window early, and `help` for the command list.

The firmware prints one JSON object per reading. Lines beginning with `#` are status messages.

```json
{"type":"temperature","value":22.60,"unit":"C","source":"0x2B6E","endpoint":1,"uptime_ms":18042}
{"type":"humidity","value":41.00,"unit":"%RH","source":"0x2B6E","endpoint":1,"uptime_ms":18058}
```

Compatibility depends on the thermometer supporting the standard Zigbee temperature and humidity measurement clusters. This project has no Wi-Fi or web server. The greenhouse repository’s existing FireBeetle proxy is the separate option for the Aqara WSDCGQ11LM and its manufacturer-specific reports.

## Forward readings to the M5Stack Core2

The original Core2 uses Port A as a 3.3 V UART at **115200 baud, 8N1**.

| Core2 Port A | FireBeetle 2 ESP32-C6 |
| --- | --- |
| SDA / GPIO32, now RX | TX / GPIO16 |
| SCL / GPIO33, now TX | RX / GPIO17 |
| GND | GND |

Power both boards over USB. Leave the Core2 Port A **5 V** pin unconnected. The Core2 TX pin is configured and can be wired as shown. Measurements flow from the FireBeetle to the Core2. [M5Stack Core2 pinout](https://docs.m5stack.com/en/core/Core2) · [DFRobot FireBeetle pinout](https://wiki.dfrobot.com/dfr1075/)

From the repository root, run `pio run -e m5stack-core2-zigbee-uart-proxy` or use the [Core2 firmware image](../../firmware/core2/m5stack-core2-zigbee-uart-proxy.bin). The Core2 runs the existing Wi-Fi dashboard, temperature and humidity history, and Pushover alerts. Press the Core2’s **A** button for the proxy setup Wi-Fi QR code. Pair the thermometer at the FireBeetle using its **BOOT** button or USB serial.

The Core2 shows the latest live temperature even while its setup hotspot is running. To check reception over the Core2’s USB serial port, type `ZIGBEE STATUS` at 115200 baud. **Waiting for FireBeetle UART** means the Core2 has yet to receive a UART frame. **Waiting for Zigbee thermometer** means it has received the FireBeetle heartbeat and is waiting for temperature data.

## Forward readings to the LMS touchscreen proxy

The FireBeetle also sends its measurements over 3.3 V UART. USB serial keeps the JSON output and pairing commands.

| FireBeetle 2 ESP32-C6 | LMS-ESP32v2 |
| --- | --- |
| TX / GPIO16 | GPIO22, configured as UART RX |
| GND | GND |

Power both boards through their own USB connections and leave the power pins and FireBeetle RX unconnected. The LMS listens at 115200 baud, 8N1. The wiring uses the FireBeetle pin labeled **TX**. [DFRobot pinout](https://wiki.dfrobot.com/dfr1075/)

From the greenhouse repository root, build the touchscreen firmware with `pio run -e lms-esp32v2-zigbee-uart-proxy`. It keeps the LMS Wi-Fi settings, touchscreen layout, history, temperature limits, and Pushover alerts. Follow the [LMS Wi-Fi setup instructions](../setup.md) if needed. Pair the thermometer at the FireBeetle. The LMS dashboard shows received temperatures and humidity and distinguishes a missing UART link from a silent thermometer.

The UART uses short, newline-terminated frames such as `GHZ1,T,2260` for 22.60 °C or `GHZ1,H,4100` for 41.00% RH. The FireBeetle sends a heartbeat every 15 seconds while its coordinator is ready, including while a sensor sleeps.
