# TTGO greenhouse Wi-Fi sensor

This project runs on the original LilyGO TTGO T-Display ESP32. It reads a wired DS18B20 and serves the greenhouse dashboard directly over 2.4 GHz Wi-Fi. It shares the proxy’s dashboard, LittleFS history, sampling interval, temperature limits, offline alerts, and Pushover settings.

## Wire the probe

| DS18B20 | TTGO T-Display |
| --- | --- |
| DQ | GPIO27 |
| VDD | 3V3 |
| GND | GND |
| Pull-up | 4.7 kΩ between GPIO27 and 3V3 |

## Build and flash

Open [`projects/ttgo-wifi-sensor`](../../projects/ttgo-wifi-sensor) as a PlatformIO project, or run these commands from the repository root.

```sh
pio run -d projects/ttgo-wifi-sensor
pio run -d projects/ttgo-wifi-sensor -t upload --upload-port /dev/cu.usbserial-YOUR_PORT
```

The [merged firmware image](../../projects/ttgo-wifi-sensor/firmware/ttgo-wifi-sensor.bin) can also be flashed at offset `0x0`.

## Configure Wi-Fi

1. On first boot or if the saved network is unavailable, join the `Greenhouse-Sensor-XXXXXX` setup network shown on the display. The default setup Wi-Fi password is `admin123`.
2. Open [the setup page](http://192.168.4.1/), select **Open settings**, and save the 2.4 GHz network under **Home Wi-Fi**.
3. Rejoin home Wi-Fi and open the IP shown on the TTGO. The display also shows the Wi-Fi signal strength in dBm. Hold the right button for two seconds to reopen setup mode. Saving Wi-Fi settings or rebooting exits manually selected setup mode.

The dashboard and settings are open to anyone who can reach the sensor. **Settings → Setup Wi-Fi** changes the setup network password. **Settings → Sampling** controls both probe readings and history entries. The sensor keeps Wi-Fi active so the website remains reachable.

The display shows local time in CET or CEST after NTP synchronization. It shows **NTP pending** while waiting for the first sync.

The history table and chart can show Wi-Fi signal strength in dBm as recorded with each temperature sample. Samples taken while disconnected show a dash for Wi-Fi signal strength.
