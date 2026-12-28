#pragma once

#include "GreenhouseHeaters.h"
#include "GreenhouseLora.h"

namespace gh {

enum class HeaterPacketKind : uint8_t { Status = 0x71, Reply, Save, Switch, Event, EventAck };
constexpr uint8_t HeaterEventSupport = 0xe1;
constexpr uint8_t HeaterProgressMask = 0x0f;
constexpr uint8_t HeaterBurstMask = 0x03;

struct __attribute__((packed)) HeaterWireConfig {
  uint32_t codes[HeaterActionCount];
  int16_t temperature[HeaterTriggerCount];
  uint8_t actions[HeaterTriggerCount];
  uint8_t formats;
  uint8_t burst;
};

struct __attribute__((packed)) HeaterWireEvent {
  uint32_t ageSeconds;
  int16_t temperature;
  uint16_t humidity;
  int8_t bleRssi;
  uint8_t action;
  HeaterSource source;
};

struct __attribute__((packed)) HeaterPacket {
  uint32_t session;
  uint32_t slot;
  uint32_t id;
  uint16_t revision;
  HeaterPacketKind kind;
  uint8_t detail;
  HeaterWireConfig data;
  uint8_t authenticator[8];
};

static_assert(sizeof(HeaterWireConfig) == 24 && sizeof(HeaterPacket) == Rak811::MaxPayload,
              "KaKu control packets must fit a single LoRa reply");
static_assert(sizeof(HeaterWireEvent) <= sizeof(HeaterWireConfig), "Heater event exceeds the LoRa reply payload");

bool heaterLinkConfigured();
bool sealHeaterPacket(HeaterPacket& packet);
bool openHeaterPacket(HeaterPacket& packet);
HeaterWireConfig packHeaterConfig(const HeaterConfig& config);
bool unpackHeaterConfig(const HeaterWireConfig& wire, HeaterConfig& config);

}  // namespace gh
