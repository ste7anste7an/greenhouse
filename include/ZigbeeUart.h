#pragma once

#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace gh {

constexpr unsigned ZigbeeUartBaud = 115200;
constexpr uint32_t ZigbeeUartHeartbeatMs = 15000;
constexpr uint32_t ZigbeeUartLinkTimeoutMs = 3 * ZigbeeUartHeartbeatMs;
constexpr uint32_t ZigbeeUartSensorTimeoutMs = 3 * 60 * 60 * 1000UL;
constexpr char ZigbeeUartPrefix[] = "GHZ1,";

enum class ZigbeeUartKind : char { Temperature = 'T', Humidity = 'H', Heartbeat = 'P' };

struct ZigbeeUartReport {
  ZigbeeUartKind kind;
  int16_t value;
};

inline bool parseZigbeeUartReport(const char* line, ZigbeeUartReport& report) {
  constexpr size_t PrefixLength = sizeof(ZigbeeUartPrefix) - 1;
  if (strncmp(line, ZigbeeUartPrefix, PrefixLength) != 0 ||
      line[PrefixLength] == '\0' || line[PrefixLength + 1] != ',') {
    return false;
  }
  const char* number = line + PrefixLength + 2;
  const char* digits = *number == '-' ? number + 1 : number;
  if (*digits < '0' || *digits > '9') {
    return false;
  }
  char* end;
  const long value = strtol(number, &end, 10);
  if (*end) {
    return false;
  }
  const auto kind = static_cast<ZigbeeUartKind>(line[PrefixLength]);
  switch (kind) {
    case ZigbeeUartKind::Temperature:
      if (value < -5500 || value > 12500) return false;
      break;
    case ZigbeeUartKind::Humidity:
      if (value < 0 || value > 10000) return false;
      break;
    case ZigbeeUartKind::Heartbeat:
      if (value != 0) return false;
      break;
    default:
      return false;
  }
  report = {kind, static_cast<int16_t>(value)};
  return true;
}

}  // namespace gh
