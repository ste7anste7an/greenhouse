#pragma once

#ifdef GREENHOUSE_ZIGBEE_SENSOR
#include "Greenhouse.h"

namespace gh {

constexpr uint32_t ZigbeeReadingTimeout = 3 * 60 * 60 * 1000UL;
constexpr uint8_t ZigbeePairingSeconds = 120;
constexpr uint16_t ZigbeeUnknownHumidity = UINT16_MAX;

struct ZigbeeReading {
  int16_t temperature = InvalidTemperature;
  uint16_t humidity = ZigbeeUnknownHumidity;  // Hundredths of % RH
  uint16_t pressure = 0;                      // Tenths of hPa, 0 when unknown
  uint16_t batteryMv = 0;
  int8_t batteryPercent = -1;
  int16_t lqi = -1;
  uint32_t lastReport = 0;
  uint32_t temperatureAt = 0;
  uint8_t ieee[8]{};
};

enum class ZigbeeState : uint8_t { Idle, Starting, Ready, Failed };

bool beginZigbee(const uint8_t (&sensor)[8], uint8_t wifiChannel);
ZigbeeState zigbeeState();
uint8_t zigbeeChannel();
bool openZigbeePairing();
bool closeZigbeePairing();
bool zigbeePairingOpen();
bool zigbeeDeviceAnnounced();
void setZigbeeTrace(bool enabled);
bool readZigbee(ZigbeeReading& reading);
void acceptZigbeeSensor(const uint8_t (&sensor)[8]);
bool hasZigbeeSensor(const uint8_t (&sensor)[8]);

}  // namespace gh
#endif
