#pragma once

#include "Greenhouse.h"

namespace gh {

constexpr uint16_t InvalidHumidity = UINT16_MAX;
constexpr uint8_t UnknownBatteryPercent = UINT8_MAX;

enum class BleScanState : uint8_t { Starting, Scanning, Failed };

struct BleThermometer {
  uint8_t address[6]{};
  bool detected = false;
  bool encrypted = false;
#ifdef GREENHOUSE_UNIT_C6L
  bool mjwsd06mmc = false;
  bool bindKeyAccepted = false;
  uint32_t directAt = 0;
#endif
  int8_t rssi = UnknownRssi;
  uint32_t seenAt = 0;
  int16_t temperature = InvalidTemperature;
  uint32_t temperatureAt = 0;
  uint16_t humidity = InvalidHumidity;  // Hundredths of % RH
  uint32_t humidityAt = 0;
  uint8_t batteryPercent = UnknownBatteryPercent;
};

constexpr size_t BleDiscoveryCapacity = 8;

void startBleScan();
BleScanState bleScanState();
bool readBleAdvertisement(const uint8_t* data, size_t size, BleThermometer& observation,
                          const uint8_t* bindKey = nullptr);
void followBleThermometer(const uint8_t* address, const uint8_t* bindKey = nullptr);
bool readBleThermometer(const uint8_t* address, BleThermometer& device);
void nearbyBleThermometers(BleThermometer (&devices)[BleDiscoveryCapacity]);
#ifdef GREENHOUSE_UNIT_C6L
void resumeC6lBleScan();
void recordC6lBleGattReading(BleThermometer& observation, uint32_t generation);
#endif

}  // namespace gh
