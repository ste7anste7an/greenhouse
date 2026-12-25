#pragma once

#ifdef GREENHOUSE_LILYGO_OTA
#include <Preferences.h>
#include <WebServer.h>

namespace gh {
void registerFirmwareUpdate(WebServer& web, Preferences& settings, bool settingsReady);
bool handleFirmwareUpdateCommand(const char* command);
void finishFirmwareUpdateRequest();
void confirmFirmwareBoot(bool storageReady);
}
#endif
