# Greenhouse Temperature Monitor: ESP32 Design Notes

*Design session summary, 18–19 December 2026*

---

## 1. Requirements

| Item | Requirement |
|---|---|
| Location | Greenhouse a few tens of meters from the house |
| Power in greenhouse | Limited (battery, possibly a small solar panel) |
| Measurement interval | Every 10 minutes |
| Microcontroller | ESP32 |
| Sensors | DS18B20 temperature probe; possibly DHT22 (temperature + humidity) |
| Connectivity | Home Wi-Fi in the house |
| Option | Two ESP32s, one in the greenhouse and one in the house, needed only if the greenhouse Wi-Fi signal is too weak |

---

## 2. Main recommendation

- **On USB/mains power with a good Wi-Fi signal**, one ESP32 joining the home Wi-Fi every 10 minutes works fine.
- **On battery, use two ESP32s with ESP-NOW even if the Wi-Fi signal reaches.**
  - Joining Wi-Fi (association, DHCP, TCP/MQTT) keeps the radio on for about **1–3 s** per reading.
  - An ESP-NOW packet goes out roughly **150–300 ms** after the chip wakes.
  - That is about **5–10× less energy per reading**.

### Testing the Wi-Fi signal in the greenhouse

Measure the RSSI with a phone app or a small ESP32 Wi-Fi scan sketch.

| RSSI at greenhouse | Verdict |
|---|---|
| Above about −70 dBm | Fine for a direct Wi-Fi connection |
| −70 to −80 dBm | Marginal |
| Below about −80 dBm | Use the two-ESP32 gateway setup |

### Options for extra range

A few tens of meters normally needs none of these, especially if the gateway sits near a window.

- An ESP32 module with an external antenna connector (e.g. **ESP32-WROOM-32U** + a 2.4 GHz antenna).
- Espressif's **Long Range (LR) mode**, which only works between Espressif devices and has a lower data rate.
- Placing the gateway ESP32 at a window facing the greenhouse.

---

## 3. Architecture

```
 Greenhouse (battery)                      House (USB powered)
┌──────────────────────┐   ESP-NOW     ┌───────────────────────┐   Wi-Fi    ┌──────────────┐
│ ESP32 sensor node    │ ────DATA────► │ ESP32 gateway         │ ─────────► │ MQTT / Home  │
│ DS18B20 (+ RH sensor)│ ◄────ACK───── │ STA on home Wi-Fi     │            │ Assistant /  │
│ deep sleep 10 min    │               │ + ESP-NOW same channel│            │ InfluxDB ... │
└──────────────────────┘               └───────────────────────┘            └──────────────┘
```

**Channel constraint:** the gateway stays connected to the home Wi-Fi and receives ESP-NOW at the same time. Both use one radio, so **ESP-NOW runs on whatever channel the router uses**.

- The sensor node must find that channel and remember it.
- Routers (and especially mesh systems) can change channel on their own, so the protocol includes a channel search.
- Fixing the router to a channel (e.g. 1, 6 or 11) reduces searching, but the search keeps the system working either way.

---

## 4. Protocol

The packets are small and fixed-size, and all values are integers, so no floats go over the air. Both packets are about 20 bytes, far below the ESP-NOW limit of 250 bytes.

### 4.1 Packet definitions

```c
#define GH_MAGIC   0x4847   // "GH"
#define GH_VERSION 1
enum : uint8_t { MSG_DATA = 1, MSG_ACK = 2 };

typedef struct __attribute__((packed)) {
  uint16_t magic;
  uint8_t  version;
  uint8_t  type;        // MSG_DATA / MSG_ACK
  uint8_t  node_id;     // allows more greenhouses/nodes later
  uint16_t seq;         // kept in RTC memory across deep sleep
} gh_hdr_t;

typedef struct __attribute__((packed)) {   // node -> gateway
  gh_hdr_t hdr;
  uint8_t  flags;        // b0 DS18B20 ok, b1 RH sensor ok, b2 cold boot, b3 more backlog follows
  int16_t  t_probe;      // DS18B20, 0.01 °C (INT16_MIN = invalid)
  int16_t  t_air;        // DHT22/SHT4x, 0.01 °C
  uint16_t rh;           // 0.01 %RH
  uint16_t vbat_mv;
  uint8_t  retries;      // attempts needed in previous cycle (link-quality stat)
  int8_t   rssi_ack;     // dBm at which node heard the last ACK
  uint32_t age_s;        // 0 = live reading, >0 = buffered reading, this many s old
} gh_data_t;

typedef struct __attribute__((packed)) {   // gateway -> node
  gh_hdr_t hdr;          // seq = echo of DATA seq
  uint8_t  channel;      // gateway's current Wi-Fi channel
  int8_t   rssi;         // dBm at which gateway heard the node
  uint16_t interval_s;   // next sleep interval (remote config, default 600)
  uint32_t unix_time;    // for clock/drift correction
  uint8_t  cmd;          // 0 = none, 1 = stay awake 60 s (e.g. for OTA), ...
} gh_ack_t;
```

### 4.2 Field notes

| Field | Purpose |
|---|---|
| `magic`, `version` | Reject foreign or incompatible packets; allows protocol upgrades |
| `node_id` | Supports more sensor nodes later |
| `seq` | Lets the gateway drop duplicates; stored in RTC memory so it survives deep sleep |
| `flags.b2` (cold boot) | Tells the gateway that `seq` restarted after a power loss |
| `flags.b3` (more backlog) | More buffered readings follow in this cycle |
| `t_probe`, `t_air`, `rh` | Scaled by 100 (0.01 units); `INT16_MIN` marks an invalid reading |
| `vbat_mv` | Battery monitoring and low-battery alarm |
| `retries`, `rssi_ack` / `rssi` | Link-quality statistics in both directions |
| `age_s` | 0 = live reading; >0 = buffered reading, so the gateway timestamps it as *now − age_s* |
| `channel` (ACK) | Tells the node the gateway's current channel |
| `interval_s` (ACK) | Lets you change the measurement interval remotely without reflashing |
| `unix_time` (ACK) | Optional time sync / drift correction |
| `cmd` (ACK) | Remote commands, e.g. stay awake for an OTA firmware update |

### 4.3 Two levels of acknowledgement

1. **ESP-NOW send callback:** confirms that the gateway's *radio* received the packet.
2. **Application `MSG_ACK`:** confirms that the gateway *firmware* handled it, and delivers the channel, the sleep interval and any commands.

---

## 5. Sensor node behavior (each wake cycle)

1. **Wake** from the deep-sleep timer.
2. **Read the sensors before turning the radio on.**
   - Start the DS18B20 conversion first.
   - Use **11-bit resolution**: 375 ms conversion with 0.125 °C steps, which is plenty for a greenhouse. The 12-bit default takes 750 ms.
3. **Start Wi-Fi in STA mode without connecting.**
   - Set the channel saved in RTC memory.
   - Start ESP-NOW and add the gateway's MAC address as an **encrypted peer**.
4. **Send `MSG_DATA` and wait up to about 50 ms for `MSG_ACK`.**
5. **If no ACK arrives:**
   - Retry **twice** on the same channel.
   - Then **search channels 1–13** (the EU range): send on each channel, wait about 30 ms, and save the channel that answers.
   - If nothing answers, store the reading in a **ring buffer in RTC memory** (e.g. the last 24 readings) and go back to sleep.
   - While the gateway stays unreachable, do the full channel search only **about once an hour** to save battery.
6. **Send any backlog.** After a successful ACK, send buffered readings with `age_s > 0`.
7. **Sleep for `interval_s` minus the time spent awake.**
   - The ESP32's internal RTC clock drifts by a few percent, so the interval won't be exactly 10 minutes.
   - This doesn't matter because the gateway timestamps on receipt, and `unix_time` in the ACK can correct it.

---

## 6. Gateway behavior

- **Connect to Wi-Fi first, then start ESP-NOW**, so it runs on the router's channel.
- **Turn Wi-Fi power save off** with `esp_wifi_set_ps(WIFI_PS_NONE)`. The gateway is on USB power, and power save can make it miss ESP-NOW packets.
- **In the receive callback, do as little as possible:**
  - Check magic, version, length and the sender MAC.
  - Send the ACK.
  - Put the data in a queue.
  - Do the MQTT/HTTP publishing in `loop()`, **never inside the callback**, which runs in the Wi-Fi task.
- **Duplicates:**
  - Remember the last `seq` per node.
  - If an ACK was lost and the node sends the same reading again, ACK again but don't publish twice.
  - A packet with the cold-boot flag resets this state.
- **Offline alarm:** if no data arrives for about **30 minutes**, publish an "offline" status. This matters for frost alarms.
- **Output options:**
  - MQTT to Home Assistant, using MQTT discovery so the sensors appear automatically.
  - Node-RED / InfluxDB / Grafana.
  - A simple web page served by the gateway itself.
  - Example topics: `greenhouse/<node_id>/temperature`, `.../humidity`, `.../battery`, `.../rssi`, `.../status`.

### Arduino-ESP32 core 3.x note

The ESP-NOW receive callback signature changed in core 3.x:

```c
void onRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len);
```

`info->rx_ctrl->rssi` gives the RSSI of the received packet, and `info->src_addr` gives the sender's MAC address.

---

## 7. Security

- Use ESP-NOW's built-in **encryption** (PMK + LMK) for unicast traffic.
- Configure both MAC addresses on both sides: the node knows the gateway MAC, and the gateway knows the node MAC(s).
- Other ESP-NOW devices nearby then can't inject fake readings.
- Broadcast packets can't be encrypted, which is why the protocol uses unicast to a known MAC.
- The `magic` and `version` checks also reject unrelated traffic.

---

## 8. Power budget

**The board matters more than the protocol.** These are rough estimates for one reading every 10 minutes (144 readings/day).

| Component | Estimate |
|---|---|
| Sensor node active time with ESP-NOW | ~1–1.5 mAh/day |
| Deep sleep, bare module or low-power board (~10–20 µA) | ~0.3–0.5 mAh/day |
| Deep sleep, **standard DevKit board** (AMS1117 regulator + USB-serial chip, several mA) | **>100 mAh/day**, which drains a battery in a few weeks |
| Direct Wi-Fi instead of ESP-NOW (1–3 s at ~100 mA per reading) | Roughly 5–10× more active energy |

### Board recommendations for the sensor node

- Low deep-sleep current boards: e.g. **FireBeetle ESP32, TinyPICO**.
- Or a bare ESP32 / **ESP32-C3** module with a **low-quiescent LDO** (HT7333, MCP1700).
- Avoid generic DevKit boards for battery use.

### Battery options

- **18650 Li-ion** + low-Iq LDO. With a low-power board, it lasts many months.
- **LiFePO4 cell (3.2 V nominal, 3.6 V max)**: can power the ESP32 **directly without a regulator**.
- **Cold warning:** neither Li-ion nor LiFePO4 should be **charged below 0 °C**. This matters for a solar charger in a winter greenhouse.

---

## 9. Sensors

### DS18B20: good choice

- Use the **waterproof probe** version.
- Use **3-wire (non-parasitic) mode** with a **4.7 kΩ pull-up** on the data line.
- Standby current is negligible, so there's no need to switch its power.
- Use 11-bit resolution (375 ms, 0.125 °C).
- Cheap clones are common, and some misbehave, especially in parasitic mode.

### DHT22: weaker choice for this job

- It needs about **1–2 s after power-up** before reading reliably, which doubles the awake time.
- It draws about **50 µA in standby** unless you switch its power with a GPIO or MOSFET.
- In a humid greenhouse it often gets **stuck around 99.9 % RH**.

### Better humidity alternatives (I²C)

- **SHT40 / SHT31** or **BME280**:
  - A reading within milliseconds.
  - Near-zero standby current.
  - More accurate than the DHT22, and they measure temperature too.
- For a greenhouse, an **SHT40 with a protective filter cap** is the best fit.

### Sensor placement

- **Shade the sensor.** In direct sun inside a greenhouse it can read **10 °C or more too high**.
- Put it in a shaded, ventilated **radiation shield**. A stack of white plastic plant saucers works well as a DIY version.

---

## 10. Open decisions / next steps

1. **Measure the Wi-Fi RSSI** in the greenhouse to confirm whether the gateway is needed. On battery, the gateway setup is recommended anyway.
2. **Choose the humidity sensor:** DS18B20 only, DHT22, or SHT40 (recommended).
3. **Choose the output target for the gateway:** Home Assistant via MQTT, Node-RED/InfluxDB, or something else.
4. **Choose the sensor-node board and battery:** low-power ESP32/ESP32-C3 board, 18650 Li-ion or LiFePO4, with or without solar.
5. **Write the firmware:**
   - The sensor-node sketch: deep sleep, sensor reading, ESP-NOW send, channel search, RTC backlog buffer.
   - The gateway sketch: Wi-Fi + ESP-NOW, ACK, duplicate filtering, MQTT publishing, offline detection.
