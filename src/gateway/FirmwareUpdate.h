#pragma once

#ifdef GREENHOUSE_LILYGO_OTA
#include <Preferences.h>
#include <WebServer.h>

namespace gh {
bool firmwareUploadOnLan(WebServer& web);
void registerFirmwareUpdate(WebServer& web, Preferences& settings, bool settingsReady
#ifdef GREENHOUSE_FIRMWARE_PULL
                            , void (*onLocalUpload)(bool) = nullptr
#endif
                            );
bool handleFirmwareUpdateCommand(const char* command);
void finishFirmwareUpdateRequest();
void confirmFirmwareBoot(bool storageReady);
#ifdef GREENHOUSE_FIRMWARE_PULL
bool claimFirmwareWriter();
void releaseFirmwareWriter();
bool firmwareUpdatePasswordMatches(const String& password);
bool authorizeGatewayWeb(WebServer& web, const String* csrf = nullptr, bool allowSetup = false);
bool stageFirmwareUpdatePassword(uint32_t address, const char* password);
void discardStagedFirmwareUpdatePassword();
enum class FirmwareDownloadPhase : uint8_t { Idle, Queued, Catalog, Downloading, Verifying, Restarting, Failed };
constexpr uint8_t UnknownFirmwareUpdatePercent = UINT8_MAX;
struct FirmwareDownloadProgress {
  FirmwareDownloadPhase phase;
  uint8_t percent;
};
FirmwareDownloadProgress firmwareDownloadProgress();
#ifdef GREENHOUSE_UNIT_C6L
FirmwareDownloadProgress firmwareUpdateProgress();
bool firmwareOperationBusy();
#endif
void registerFirmwareDownload(WebServer& web, const String& csrf);
#endif
}
#endif
