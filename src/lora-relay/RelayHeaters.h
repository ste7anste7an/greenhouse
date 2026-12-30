#pragma once

#include <stdint.h>

class String;
class WebServer;

namespace gh {

struct HeaterPacket;
class HtmlResponse;

void beginRelayHeaters();
void resetRelayHeaterTemperature();
void observeRelayHeaterTemperature(int16_t temperature, uint32_t sampledAt, uint16_t humidity, int8_t bleRssi);
void serviceRelayHeaters();
uint8_t relayHeaterOnMask();
bool makeRelayHeaterProbe(HeaterPacket& packet, uint32_t slot);
bool receiveRelayHeaterReply(HeaterPacket& packet, uint32_t slot);
void relayHeaterProbeFailed();
void showRelayHeaterSections(HtmlResponse& page, const String& csrf);
void registerRelayHeaters(WebServer& web, const String& csrf, bool (*viaSetupWifi)());

}  // namespace gh
