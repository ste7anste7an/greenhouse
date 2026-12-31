#pragma once

#include "GreenhouseLora.h"

namespace gh {

void beginTtgoLoraDisplay();
void showTtgoLoraSetupWifi(const char* ssid, const char* password);

void showTtgoLoraRelay(int16_t temperature, uint16_t humidity, int rssi, int snr,
                       uint32_t probes, uint32_t probeReplies, LoraDisplayLink link, uint8_t heaterOnMask);

void showTtgoLoraGateway(const char* ip, const char* clock, int16_t temperature, uint16_t humidity,
                         uint8_t batteryPercent, uint8_t heaterOutputs,
                         bool heard, bool online, bool remoteConnected);

#if defined(GREENHOUSE_LORA_GATEWAY) && defined(GREENHOUSE_FIRMWARE_PULL)
struct FirmwareDownloadProgress;
void showTtgoLoraGatewayUpdate(FirmwareDownloadProgress progress);
#endif

}  // namespace gh
