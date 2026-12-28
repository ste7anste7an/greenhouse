#pragma once

namespace gh {
void startRemoteTunnel();
bool remoteTunnelConnected();
#ifdef GREENHOUSE_RELAY_MAINTENANCE
bool pauseRelayTunnel();
void resumeRelayTunnel();
#endif
}
