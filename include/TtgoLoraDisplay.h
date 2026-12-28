#pragma once

#include <Arduino.h>

namespace gh {

void beginTtgoLoraDisplay();
void showTtgoLoraSetupWifi(const char* ssid);

enum class LoraDisplayLink { Waiting, Failed, Connected };

void showTtgoLoraRelay(int16_t temperature, uint16_t humidity, int rssi, int snr,
                       uint32_t probes, uint32_t probeReplies, LoraDisplayLink link, uint8_t heaterOnMask);

void showTtgoLoraGateway(const char* ip, const char* clock, int16_t temperature, uint16_t humidity,
                         bool heard, bool online, bool remoteConnected,
                         const char* updateStatus, bool updateFailed);

}  // namespace gh
