#pragma once

#ifdef GREENHOUSE_LILYGO_OTA
#include <Preferences.h>
#include <WebServer.h>

namespace gh {
void registerFirmwareUpdate(WebServer& web, Preferences& settings, bool settingsReady);
bool handleFirmwareUpdateCommand(const char* command);
void finishFirmwareUpdateRequest();
void confirmFirmwareBoot(bool storageReady);
#ifdef GREENHOUSE_FIRMWARE_PULL
bool claimFirmwareWriter();
void releaseFirmwareWriter();
bool firmwareUpdatePasswordMatches(const String& password);
bool stageFirmwareUpdatePassword(uint32_t address, const char* password);
void discardStagedFirmwareUpdatePassword();
enum class FirmwareDownloadPhase : uint8_t { Idle, Queued, Catalog, Downloading, Verifying, Restarting, Failed };
struct FirmwareDownloadProgress {
  FirmwareDownloadPhase phase;
  uint8_t percent;
};
FirmwareDownloadProgress firmwareDownloadProgress();
void registerFirmwareDownload(WebServer& web, const String& csrf);
#endif
}
#endif
