# WisNode LoRa range test

## GPS coverage test

Use the `m5stack-core2-coverage-test` build to map link quality while walking
or driving. The Core2 measures the replies and writes a CSV to microSD. The
Mac controls WisNode 1 and writes an independent CSV. Join the files on
`run` and `probe_seq` to map missing packets and both signal directions.

| Mobile hardware | Connection |
| --- | --- |
| Core2 red Port A, SDA / GPIO32 | WisNode 2 P5 module-side TXD |
| Core2 red Port A, SCL / GPIO33 | WisNode 2 P5 module-side RXD |
| Core2 Port A ground | WisNode 2 ground |
| Core2 black Port B | GPS Unit with its straight Grove cable |
| Mac USB | WisNode 1 P5 jumpers fitted across CTX–RXD and CRX–TXD |

Remove the two P5 USB-UART routing jumpers on **WisNode 2** for the Core2
connection. Keep both BOOT jumpers in their normal positions. Power the
mobile WisNode through its own USB connector and leave the Port A 5 V wire
disconnected. Attach an 868 MHz antenna to each radio. The two WisNodes use
P2P mode with 115200 baud UART.

[Core2 pinout](https://docs.m5stack.com/en/core/Core2) · [WisNode P5 wiring](https://pdf.direnc.net/upload/wisnode-lora.pdf#page=2)

Build and flash the Core2 application, substituting its USB serial port.
Insert a FAT32 microSD card before power-up.

```sh
pio run -d projects/rak811-range-test -e m5stack-core2-coverage-test \
  -t upload --upload-port /dev/cu.usbserial-YOUR_CORE2
```

Run the Mac responder from the repository root, substituting **WisNode 1's**
port. Keep the MacBook lid open while the test runs. `caffeinate` prevents
idle sleep until you stop the responder with Ctrl-C.

```sh
caffeinate -i ~/.platformio/penv/bin/python -B \
  projects/rak811-range-test/coverage.py /dev/cu.usbserial-YOUR_WISNODE
```

1. Wait for a GPS fix and check **SD ready** on the Core2.
2. Tap **A New test** on the LVGL screen or press the Core2's **A** button.
   The large TX and RX counts show probes and matching replies. **Loss**
   counts completed probes that did not get a reply. **Up** and **Down**
   show the last successful exchange's RSSI (dBm) and SNR (dB).
   The screen also shows the run ID and current GPS position.
   The mobile log is `/range-<run>.csv`. The Mac writes a timestamped
   `coverage-mac-*.csv`. For a drive, start and stop while parked or have a
   passenger operate the Core2.
3. Tap **B Stop** or press the Core2's **B** button to end the run after the
   current exchange. The run continues until you stop it. Press A again to
   begin a fresh run and log. Restart the run if the Mac responder restarts
   so both counters start together.

The Core2 logs every probe, including UART errors and timeouts, with its GPS
position at send time, GPS age, satellite count, and any received signal
measurements. The full Core2 CSV fields are:

| Measurement | CSV fields |
| --- | --- |
| Probe identity and time | `run`, `probe_seq`, `gps_utc`, `uptime_ms` |
| GPS at transmission | `latitude_deg`, `longitude_deg`, `gps_age_ms`, `satellites`, `gps_cn0_dbhz`, `gps_accuracy_m` |
| Exchange outcome | `result`, `uart_accepted`, `reply_seq`, `mac_received`, `reply_ms` |
| Signal in both directions | `uplink_rssi_dbm`, `uplink_snr_db`, `downlink_rssi_dbm`, `downlink_snr_db` |
| Cumulative round-trip loss | `round_trip_missing`, `round_trip_loss_pct` |

A missing or stale GPS fix leaves the coordinate fields blank. `reply_ms`
includes the radio and serial turnaround. The Mac logs gaps through the highest
probe sequence it has received and assigns an independent counter to each reply attempt. Each reply
echoes its probe counter and carries the Mac's uplink RSSI/SNR. The Core2
measures downlink RSSI/SNR and returns its cumulative reply count with its next
probe. Merge the logs to account for missed probes after the last packet the Mac
heard and to distinguish uplink loss from unconfirmed replies.

The Mac checks packet counters against the probe cadence and preceding replies.
A new run ID needs two consistent probes before it can replace the active run.
This keeps a stray frame from ending the current logging session.

### Packet rate and airtime

Both radios use **869.525 MHz, SF7, 125 kHz, coding rate 4/5 and 5 dBm**. The
Core2 sends at most one 16-byte probe every **900 ms**, or about 1.11 per second.
If a reply is missing, it allows up to 1.1 seconds to complete the exchange.
The Mac prepares its radio for transmit after receiving a probe, then waits
until at least 500 ms after receipt before transmitting. Its 23-byte
replies are separated by a 650 ms guard after each send attempt. It skips a
reply if the deadline would place it too close to the next probe. The Mac returns
the radio to receive mode after the send acknowledgment and a short settling delay.

With an eight-symbol preamble, explicit header and CRC, the calculated airtime
is **51.456 ms per probe** and **61.696 ms per reply**. At the target rate that
is about **5.7% on the Core2** and **6.9% on the Mac radio**. The Mac's transmit
guard caps this test's reply airtime below **9.5%** even if input arrives in a
burst. These settings use the Netherlands' 869.400–869.650 MHz H4 sub-band
with a duty cycle below 10% per transmitter. The guards cover this test
traffic. [Dutch short-range device rules, annex 11](https://wetten.lawreader.nl/bwb/BWBR0036378/2025-07-01_0/) · [Semtech airtime calculation](https://cdn.sparkfun.com/assets/7/7/3/2/2/SX1276_Datasheet.pdf#page=31)

## Earlier LoRa-only test

WisNode 2 and the M5Stack Core2 transmit numbered packets with simulated temperature, humidity, and battery values. WisNode 1 stays connected to the Mac. The Mac logs each received packet's RSSI and SNR and calculates loss from the sequence numbers. No Wi-Fi is needed on the Core2.

## Connect WisNode 2 to Core2 Port A

Use the module-side UART pins on the WisNode P5 header.

| Core2 Port A | WisNode 2 |
| --- | --- |
| GPIO32 / SDA (UART RX) | TXD |
| GPIO33 / SCL (UART TX) | RXD |
| GND | GND |
| 5 V | Leave disconnected |

Remove the WisNode P5 jumpers that bridge CTX–RXD and CRX–TXD so its onboard USB serial adapter does not drive the Core2 UART. Leave BOOT in its normal position. Power the Core2 and WisNode separately over USB. A USB power bank can power the WisNode while walking. Both antennas should be attached. Use 3.3 V logic on TX and RX. [Core2 pinout](https://docs.m5stack.com/en/core/Core2) · [WisNode P5 and USB wiring](https://pdf.direnc.net/upload/wisnode-lora.pdf#page=2)

## Build and run

The experiment build replaces the running application on the Core2. It uses the project’s existing Core2 flash partition layout.

```sh
pio run -d projects/rak811-range-test -t upload --upload-port <core2-serial-port>
```

On the Mac, identify the USB port for WisNode 1 and start the collector. The PlatformIO virtual environment already includes pyserial. Keep both WisNodes in P2P mode. The code sets WisNode 1 to receive, WisNode 2 to send, and both to 869.525 MHz, SF7, 125 kHz, coding rate 4/5 and 5 dBm.

```sh
~/.platformio/penv/bin/python projects/rak811-range-test/receive.py /dev/cu.usbserial-3130 --csv lora-range.csv --reply
```

On the Core2, press **A** to start a fresh walk test of up to 600 packets at two-second intervals (about 20 minutes). If a run is in progress, the new run starts after the current packet exchange. You can also send `s` over its USB serial port at 115200 baud. Press **B** before starting to switch between two-second walk-test packets and 30-second simulated greenhouse packets. With `--reply`, the Mac waits at least 500 ms after receiving each unique uplink before switching to transmit and sending a numbered reply. It then returns to receive mode. The WisNodes take turns transmitting. The Core2 displays matching replies, their latest downlink RSSI and SNR, and the number of consecutive missed replies. When a reply arrives again, the missed-reply message clears. The Mac logs uplink reception and records whether each reply was accepted by its radio. A missing reply on the Core2 is a round-trip miss. Compare replies received on the Core2 with replies sent on the Mac to isolate downlink loss.

The CSV contains one row per distinct received packet with UTC time, run ID, sequence, simulated sensor values, RSSI in dBm, and SNR in dB. The summary includes mean RSSI and SNR and loss against the sender's announced count. Duplicate packets are ignored. If packets were missed, the collector waits until the expected end of the run plus a short grace period before counting trailing losses. A run with zero received packets produces no CSV row, so compare against the run ID on the Core2 screen when testing at the edge of coverage. Record a fresh run at each location to compare them.

## Test the GPS on Core2 Port B

The M5Stack Unit GPS U032 (AT6558 + MAX2659) can plug directly into the black
Port B on an M5GO Bottom2 or Core2 ExtPort with the supplied straight Grove
cable. The GPS test sets UART1 to 9600 baud, 8N1. Port A is available for the
WisNode connection when integrating GPS into the range test.

| Grove wire | Core2 Port B | GPS Unit |
| --- | --- | --- |
| Black | GND | GND |
| Red | 5 V | 5 V input |
| White | GPIO36 RX | TX |
| Yellow | GPIO26 TX | RX |

[M5Stack GPS Unit pinout](https://docs.m5stack.com/en/unit/Unit_GPS) · [Core2 Port B pinout](https://docs.m5stack.com/en/base/Base_M5GO_Bottom2_v1.3)

Build the standalone GPS test from the repository root.

```sh
pio run -d projects/rak811-range-test -e m5stack-core2-gps-test
```

Add `-t upload --upload-port <core2-serial-port>` to install this app on the
Core2. The LoRa-only target remains available as `m5stack-core2-range-test`.

Power up outdoors with a view of the sky. The screen distinguishes missing
UART data from NMEA data that has yet to produce a fix. It shows latitude and
longitude in decimal degrees, satellites used, the strongest recent satellite
C/N₀ in dB-Hz, GPS UTC, and the number of logged rows. **Acc** shows an approximate
horizontal accuracy in metres. It multiplies fresh GGA HDOP by an assumed
5-metre range error. It displays `--` until a fresh fix and HDOP are available.
The result is a field estimate and can vary with obstructions and reflections.

Insert a FAT32 microSD card before power-up to record a walk. Each boot with a
card creates a new file such as `/gps-0001.csv` and logs fixes and signal quality
up to once per second. Signal-only rows leave coordinates and UTC blank. Switch
the Core2 off before removing the card. USB serial also streams CSV data at
115200 baud.

```csv
utc,uptime_ms,latitude_deg,longitude_deg,satellites,cn0_peak_dbhz
```

Coordinates come from valid RMC fixes. The satellite count comes from recent
GGA data. C/N₀ is the strongest reading in the last three seconds of valid GSV
data. Fields are blank when the receiver has no current measurement. GPS UTC can
be matched against the UTC column of the Mac's LoRa log when recording a later
combined test.

USB serial adds one `# SAT` line per satellite in each GSV message. These lines
name the constellation and include the NMEA talker, satellite ID, elevation,
azimuth, and C/N₀ if the satellite is being tracked. Keep the lines for a sky
view, or filter out lines starting with `#` for coordinate CSV processing.

```text
# SAT,constellation,talker,satellite_id,elevation_deg,azimuth_deg,cn0_dbhz
# SAT,GPS,GP,25,68,053,47
# SAT,BeiDou,BD,11,09,141,16
```
