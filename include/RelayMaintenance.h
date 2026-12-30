#pragma once

#ifdef GREENHOUSE_RELAY_MAINTENANCE

#include "GreenhouseLora.h"

namespace gh {

struct RelayMaintenanceStatus {
  uint32_t reports;
  uint32_t reportReplies;
  uint32_t probes;
  uint32_t probeReplies;
  uint32_t transmitErrors;
  int16_t temperature;
  uint16_t humidity;
  int16_t downlinkRssi;
  int8_t downlinkSnr;
  bool loraOnline;
};

struct RelayMaintenanceWifi {
  bool enabled = false;
  bool connected = false;
  bool setup = false;
  char ip[16]{};
#ifdef GREENHOUSE_T190_RELAY
  char ssid[33]{};
  int32_t rssi = 0;
  int32_t channel = 0;
  unsigned disconnectReason = 0;
#endif
};

void reserveRelayTlsMemory();
void beginRelayMaintenance();
void requestRelayOtaPassword();
void serviceRelayMaintenance();
void updateRelayMaintenance(const RelayMaintenanceStatus& status);
RelayMaintenanceWifi relayMaintenanceWifi();
#ifdef GREENHOUSE_UNIT_C6L
constexpr size_t RelayBleBindKeyCapacity = 8;
enum class RelayBleSaveResult : uint8_t { Saved, KeyStoreFull, TokenRequired, Failed };
enum class RelayBleGattMode : uint8_t { Keep, Direct, Broadcast };
void relayBleSelection(uint8_t (&address)[6]);
bool relayBleHasBindKey(const uint8_t* address);
bool relayBleHasDeviceToken(const uint8_t* address);
void relayBleSavedAddresses(uint8_t (&addresses)[RelayBleBindKeyCapacity][6]);
RelayBleSaveResult saveRelayBleSelection(const uint8_t (&address)[6], const uint8_t* bindKey = nullptr,
                                        const uint8_t* deviceToken = nullptr,
                                        RelayBleGattMode mode = RelayBleGattMode::Keep);
#endif
#ifdef GREENHOUSE_T190_RELAY
bool relayWifiDiagnosticsVisible();
#endif
const char* relaySetupNetworkName();
void prepareRelayMaintenanceRestart();

}  // namespace gh

#endif
