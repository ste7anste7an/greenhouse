# WisNode LoRa range test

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
