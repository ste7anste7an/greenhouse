#pragma once

#include <WebServer.h>

void sendDashboard(WebServer& web);

String settingsPage(const String& csrf, const char* ssid, bool wifiPasswordSaved,
                    const char* pushToken, const char* pushUser, int16_t frostThreshold, bool frostAlert,
                    bool offlineAlert, const String& pushStatus, uint16_t interval, bool paired,
                    const char* pairingStatus);
