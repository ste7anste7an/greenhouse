#pragma once

#include "Greenhouse.h"

struct Reading {
  uint32_t nodeSession;
  uint32_t gatewaySession;
  uint32_t timestamp;
  int32_t sampleUptime;
  uint16_t sequence;
  int16_t probe;
  uint16_t batteryMv;
  uint8_t flags;  // Bit 0 marks a live sample. Bits 1-7 store battery percent plus one when known.
  uint8_t humidityPlusOne;  // 0 for missing or legacy records, otherwise whole % RH plus one
#ifdef GREENHOUSE_ZIGBEE_SENSOR
  uint16_t pressure;          // Tenths of hPa, 0 when unknown
  uint16_t humidityHundredths;  // UINT16_MAX when unknown
#endif

  bool isLive() const { return (flags & 1) != 0; }

  static uint8_t liveFlags(uint8_t batteryPercent) {
    return batteryPercent <= 100 ? ((batteryPercent + 1) << 1) | 1 : 1;
  }

  int batteryPercent() const {
    const int value = flags >> 1;
    return value <= 101 ? value - 1 : -1;
  }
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
  const Reading& at(size_t index) const;
  const Reading* find(uint32_t nodeSession, uint16_t sequence) const;
  size_t size() const { return count_; }
  uint32_t revision() const { return revision_; }
  bool writable() const { return writable_; }

 private:
  static constexpr size_t Capacity = 1008;
  bool load(const char* path, size_t& records);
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
