#pragma once

#include <Arduino.h>

namespace gh {

void beginTtgoWifiSensor();
bool ttgoSetupRequested();
bool sampleTtgoProbe(uint16_t interval, int16_t& temperature, uint16_t& batteryMv);
void showTtgoStatus(const char* clock, const char* address, const char* network, bool setup,
                    int16_t temperature, uint16_t batteryMv, int32_t wifiRssi);

}  // namespace gh
