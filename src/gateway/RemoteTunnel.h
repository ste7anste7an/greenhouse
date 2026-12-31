#pragma once

class WebServer;

namespace gh {
void startRemoteTunnel();
bool remoteTunnelConnected();
bool trustedRemoteTunnelRequest(WebServer& web);
#ifdef GREENHOUSE_RELAY_MAINTENANCE
bool pauseRelayTunnel();
void resumeRelayTunnel();
#endif
}
