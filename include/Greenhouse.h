#pragma once

#include <Arduino.h>
#include "SetupWifi.h"

namespace gh {

constexpr uint16_t Magic = 0x4847;
constexpr uint8_t Version = 1;
constexpr uint8_t Node = 1;
#ifdef GREENHOUSE_LORA_GATEWAY
constexpr uint16_t Interval = 30;
#else
constexpr uint16_t Interval = 600;
#endif
constexpr uint16_t MinInterval = 10;
constexpr uint16_t MaxInterval = 3600;
constexpr uint8_t LastChannel = 13;
constexpr uint8_t DefaultChannel = 1;
constexpr int16_t InvalidTemperature = INT16_MIN;
constexpr uint8_t ProbeOk = 1 << 0;
constexpr uint8_t RequestSetupWifi = 1 << 1;
constexpr uint8_t ColdBoot = 1 << 2;
constexpr uint8_t MoreBacklog = 1 << 3;
// Append one signed RSSI byte after the ACK and any setup Wi-Fi profile.
constexpr uint8_t RequestProxyRssi = 1 << 4;
constexpr uint8_t DataType = 1;
constexpr uint8_t AckType = 2;
constexpr uint8_t SignalType = 3;
constexpr int8_t UnknownRssi = 0;
constexpr uint32_t EarliestUnixTime = 1704067200;  // 2024-01-01
constexpr uint32_t MaxBacklogAge = 24 * 3600;

struct __attribute__((packed)) Header {
  uint16_t magic;
  uint8_t version;
  uint8_t type;
  uint8_t node;
  uint16_t sequence;
  uint32_t session;
};

struct __attribute__((packed)) Data {
  Header header;
  uint8_t flags;
  int16_t probe;  // Hundredths of a degree Celsius
  uint16_t batteryMv;
  uint32_t ageSeconds;
};

struct __attribute__((packed)) Ack {
  Header header;
  uint8_t channel;
  uint16_t intervalSeconds;
  uint32_t unixTime;
};

struct __attribute__((packed)) AckWithSetupWifi {
  Ack ack;
  SetupWifi setup;
};

struct __attribute__((packed)) LinkSignal {
  Header header;
  int8_t sensorRssi;
};

static_assert(sizeof(Data) == 20 && sizeof(Ack) == 18 && sizeof(LinkSignal) == 12, "ESP-NOW packet layout changed");
static_assert(sizeof(AckWithSetupWifi) == 69, "Setup Wi-Fi packet layout changed");

inline bool validHeader(const Header& header, uint8_t type) {
  return header.magic == Magic && header.version == Version &&
         header.type == type && header.node == Node;
}

inline bool validTemperature(int16_t probe) {
  return probe >= -5500 && probe <= 12500;
}

inline bool validRssi(int rssi) {
  return rssi >= -127 && rssi < 0;
}

inline bool validInterval(unsigned long seconds) {
  return seconds >= MinInterval && seconds <= MaxInterval;
}

inline uint32_t unixTime() {
  const time_t now = time(nullptr);
  return now >= EarliestUnixTime ? static_cast<uint32_t>(now) : 0;
}

}  // namespace gh
