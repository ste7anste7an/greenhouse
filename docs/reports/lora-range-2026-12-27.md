# WisNode LoRa range test

27 December 2026, 13:47–13:51 CET

The Core2 sent numbered test packets through WisNode 2. WisNode 1, connected to the Mac, logged the received signal strength and sent a numbered reply to each packet it received. The radio settings were 869.525 MHz, SF7, 125 kHz bandwidth, coding rate 4/5, and 5 dBm. Each run was set to 60 packets at a nominal one-second interval.

The Mac received **all 60 packets in the one completed run**. In the other runs, the weakest received packet was **−87 dBm with 6 dB SNR**. No distance or location labels were recorded.

| Run | End state | Received through last observed sequence | Sequence gaps through last observed sequence | Mean RSSI (range) | Mean SNR | Replies sent |
|---|---|---:|---|---:|---:|---:|
| E2CF9A9E | Completed | 60/60 | 0 | −38.1 dBm (−70 to −33) | 6.6 dB | 60 |
| 89FA0BEF | Replaced by a new run | 19/21 | 2 (sequences 1 and 16) | −67.1 dBm (−73 to −62) | 7.0 dB | 19 |
| 58717E38 | Replaced by a new run | 35/37 | 2 (sequences 8 and 21) | −70.1 dBm (−87 to −64) | 6.8 dB | 35 |
| 2B844C27 | Logging stopped on request | 18/30 | 12 (sequences 1–12) | −44.7 dBm (−51 to −40) | 6.5 dB | 18 |

The Mac accepted **132 readings** and WisNode 1 accepted all **132 reply commands**. Downlink delivery and downlink signal strength are available on the Core2 screen or its USB console. They were not logged by the Mac.

For partial runs, the table counts gaps only through the last sequence the Mac saw. The raw CSV summary uses all 60 planned packets as its denominator, so its partial-run loss percentages also include the unobserved tail. Signal statistics are based on received packets.

[Raw CSV](lora-range-2026-12-27.csv)
