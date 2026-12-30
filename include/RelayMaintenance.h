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
#ifdef GREENHOUSE_T190_RELAY
bool relayWifiDiagnosticsVisible();
#endif
const char* relaySetupNetworkName();
void prepareRelayMaintenanceRestart();

}  // namespace gh

#endif
