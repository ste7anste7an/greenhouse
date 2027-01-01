#pragma once

#include "Greenhouse.h"
#include <functional>

struct Reading {
  uint32_t nodeSession;
  uint32_t gatewaySession;
  uint32_t timestamp;
  int32_t sampleUptime;
  uint16_t sequence;
  int16_t probe;
  uint16_t batteryOrBleRssi;  // Millivolts or a tagged BLE RSSI magnitude.
  uint8_t flags;  // Bit 0 marks a live sample. Bits 1-7 store battery percent plus one when known.
  uint8_t humidityPlusOne;  // 0 for missing or legacy records, otherwise whole % RH plus one
#ifdef GREENHOUSE_ZIGBEE_SENSOR
  uint16_t pressure;          // Tenths of hPa, 0 when unknown
  uint16_t humidityHundredths;  // UINT16_MAX when unknown
#endif

  bool isLive() const { return (flags & 1) != 0; }

  // BLE reports battery percentage. Store RSSI in its unused voltage field
  // so existing 24-byte records can still be read without migration.
  static constexpr uint16_t BleRssiTag = 0xff80;

  static uint16_t encodeBleRssi(int rssi) {
    return gh::validRssi(rssi) ? BleRssiTag | static_cast<uint16_t>(-rssi) : 0;
  }

  int bleRssi() const {
    return (batteryOrBleRssi & BleRssiTag) == BleRssiTag ? -static_cast<int>(batteryOrBleRssi & 0x7f) : 0;
  }

#if defined(GREENHOUSE_BLE_SENSOR) || defined(GREENHOUSE_LOCAL_PROBE)
  // BLE and local probe samples used gatewaySession for both session fields.
  // Tag the redundant nodeSession so existing history keeps its record size.
  static constexpr uint32_t WifiRssiTag = 0x57494600U;
  static constexpr uint32_t RssiMagnitudeMask = 0x7fU;

  void setWifiRssi(int rssi) {
    nodeSession = gh::validRssi(rssi)
        ? gatewaySession ^ (WifiRssiTag | static_cast<uint32_t>(-rssi))
        : gatewaySession;
  }

  int wifiRssi() const {
    const uint32_t tag = nodeSession ^ gatewaySession;
    const uint32_t magnitude = tag & RssiMagnitudeMask;
    bool tagged = (tag & ~RssiMagnitudeMask) == WifiRssiTag;
#ifdef GREENHOUSE_LORA_GATEWAY
    tagged = tagged || hasHouseSignals();
#endif
    return isLive() && tagged && magnitude ? -static_cast<int>(magnitude) : gh::UnknownRssi;
  }

#ifdef GREENHOUSE_LORA_GATEWAY
  // Store four heater output bits alongside Wi-Fi RSSI in the redundant session field.
  static constexpr uint32_t HouseSignalsTag = 0x48435000U;
  static constexpr uint32_t HeaterOutputsMask = 0xfU;
  static constexpr unsigned HeaterOutputsShift = 7;
  static constexpr uint32_t HouseSignalsMask = (HeaterOutputsMask << HeaterOutputsShift) | RssiMagnitudeMask;

  void setHouseSignals(int wifiRssi, unsigned heaterOutputs) {
    const uint32_t magnitude = gh::validRssi(wifiRssi) ? static_cast<uint32_t>(-wifiRssi) : 0;
    nodeSession = gatewaySession ^ (HouseSignalsTag | ((heaterOutputs & HeaterOutputsMask) << HeaterOutputsShift) |
                                    magnitude);
  }

  bool hasHouseSignals() const {
    return isLive() && ((nodeSession ^ gatewaySession) & ~HouseSignalsMask) == HouseSignalsTag;
  }

  unsigned heaterOutputs() const {
    return hasHouseSignals() ? ((nodeSession ^ gatewaySession) >> HeaterOutputsShift) & HeaterOutputsMask : 0;
  }
#endif
#endif

  uint16_t batteryMv() const {
    return (batteryOrBleRssi & BleRssiTag) == BleRssiTag ? 0 : batteryOrBleRssi;
  }

  static uint8_t liveFlags(uint8_t batteryPercent) {
    return batteryPercent <= 100 ? ((batteryPercent + 1) << 1) | 1 : 1;
  }

  int batteryPercent() const {
    const int value = flags >> 1;
    return value <= 101 ? value - 1 : -1;
  }
#ifdef GREENHOUSE_LORA_GATEWAY
  // Live temperature records use flags 0 through 203. Heater events share the history files.
  static constexpr uint8_t HeaterEventTag = 0xd0;
  bool isHeaterEvent() const { return (flags & 0xf0) == HeaterEventTag; }
#endif
};

#ifdef GREENHOUSE_ZIGBEE_SENSOR
static_assert(sizeof(Reading) == 28, "On-flash Zigbee history record changed");
#else
static_assert(sizeof(Reading) == 24, "On-flash history record changed");
#endif

class History {
 public:
  bool begin();
  bool append(const Reading& reading);
  bool clear();
  bool visit(const std::function<bool(const Reading&)>& visitor, size_t limit = SIZE_MAX) const;
#ifndef GREENHOUSE_BLE_SENSOR
  const Reading& at(size_t index) const;
  const Reading* find(uint32_t nodeSession, uint16_t sequence) const;
#endif
  size_t size() const { return count_; }
  uint32_t revision() const { return revision_; }
  bool writable() const { return writable_; }

 private:
  static constexpr size_t Capacity = 1008;
  bool load(const char* path, size_t& records);
#ifdef GREENHOUSE_BLE_SENSOR
  size_t olderRecords_ = 0;
#endif
  void cache(const Reading& reading);

  Reading* readings_ = nullptr;
  size_t first_ = 0;
  size_t count_ = 0;
  size_t activeRecords_ = 0;
  uint32_t revision_ = 0;
  bool mounted_ = false;
  bool ready_ = false;
  bool writable_ = false;
};
