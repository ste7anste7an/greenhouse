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
};

void reserveRelayTlsMemory();
void beginRelayMaintenance();
void requestRelayOtaPassword();
void serviceRelayMaintenance();
void updateRelayMaintenance(const RelayMaintenanceStatus& status);
RelayMaintenanceWifi relayMaintenanceWifi();
const char* relaySetupNetworkName();
void prepareRelayMaintenanceRestart();

}  // namespace gh

#endif
