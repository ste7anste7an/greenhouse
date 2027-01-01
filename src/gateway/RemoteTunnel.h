#pragma once

class WebServer;
class String;

namespace gh {
void startRemoteTunnel();
bool remoteTunnelConnected();
bool trustedRemoteTunnelRequest(WebServer& web);
#if defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
String remoteDashboardOrigin();
#endif
#ifdef GREENHOUSE_RELAY_MAINTENANCE
bool pauseRelayTunnel();
void resumeRelayTunnel();
#endif
}
