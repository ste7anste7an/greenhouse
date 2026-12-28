#include "FirmwareUpdate.h"
#include "RelayMaintenance.h"

#ifdef GREENHOUSE_LILYGO_OTA
#include <WiFi.h>
#ifdef GREENHOUSE_FIRMWARE_PULL
#include <atomic>
extern "C" {
#include <mbedtls/constant_time.h>
#include <mbedtls/platform_util.h>
}
#endif
#include <esp_ota_ops.h>
#include <esp_system.h>

#include "WebLogin.h"

// Defer Arduino's early confirmation until gateway setup finishes.
extern "C" bool verifyRollbackLater() {
  return true;
}

namespace {

constexpr char UpdatePath[] = "/firmware";
constexpr char UploadHeader[] = "X-Greenhouse-Firmware";
constexpr char PasswordKey[] = "otaPassword";
constexpr char Realm[] = "Greenhouse firmware update";

Preferences* updateSettings = nullptr;
String updatePassword;
const esp_partition_t* updatePartition = nullptr;
esp_ota_handle_t uploadHandle = 0;
size_t bytesWritten = 0;
bool uploadComplete = false;
#ifdef GREENHOUSE_FIRMWARE_PULL
std::atomic<bool> firmwareWriterBusy{false};
bool localWriter = false;
constexpr char PendingPasswordKey[] = "otaNextLogin";
struct PendingPassword {
  uint32_t partitionAddress;
  char value[129];
};

void adoptStagedPassword(uint32_t runningAddress) {
  PendingPassword pending{};
  if (updateSettings && updateSettings->getBytesLength(PendingPasswordKey) == sizeof(pending) &&
      updateSettings->getBytes(PendingPasswordKey, &pending, sizeof(pending)) == sizeof(pending)) {
    if (pending.partitionAddress != runningAddress) {
      updateSettings->remove(PendingPasswordKey);
    } else {
      const size_t length = strnlen(pending.value, sizeof(pending.value));
      if (length && length < sizeof(pending.value) &&
          updateSettings->putString(PasswordKey, pending.value) == length) {
        updatePassword = pending.value;
        updateSettings->remove(PendingPasswordKey);
      } else {
        Serial.println("Could not activate the shared firmware password.");
      }
    }
  }
  mbedtls_platform_zeroize(&pending, sizeof(pending));
}
#endif

void resetUpload() {
  if (uploadHandle) {
    esp_ota_abort(uploadHandle);
  }
  uploadHandle = 0;
  updatePartition = nullptr;
  bytesWritten = 0;
  uploadComplete = false;
#ifdef GREENHOUSE_FIRMWARE_PULL
  if (localWriter) {
    localWriter = false;
    gh::releaseFirmwareWriter();
  }
#endif
}

bool onHomeWifi(WebServer& web) {
  return WiFi.status() == WL_CONNECTED && web.client().localIP() == WiFi.localIP();
}

void receiveUpload(WebServer& web) {
  const HTTPUpload& upload = web.upload();
  switch (upload.status) {
    case UPLOAD_FILE_START:
      if (uploadHandle || uploadComplete) {
        resetUpload();
        return;
      }
      if (!onHomeWifi(web) || updatePassword.isEmpty() || web.header(UploadHeader) != "1" ||
          !web.authenticate("admin", updatePassword.c_str()) || upload.name != "firmware") {
        return;
      }
#ifdef GREENHOUSE_FIRMWARE_PULL
      if (!gh::claimFirmwareWriter()) return;
      localWriter = true;
#endif
      updatePartition = esp_ota_get_next_update_partition(nullptr);
      if (!updatePartition ||
          esp_ota_begin(updatePartition, OTA_WITH_SEQUENTIAL_WRITES, &uploadHandle) != ESP_OK) {
        resetUpload();
      }
      break;
    case UPLOAD_FILE_WRITE:
      if (uploadHandle) {
        if (upload.currentSize > updatePartition->size - bytesWritten ||
            esp_ota_write(uploadHandle, upload.buf, upload.currentSize) != ESP_OK) {
          resetUpload();
          return;
        }
        bytesWritten += upload.currentSize;
      }
      break;
    case UPLOAD_FILE_END:
      uploadComplete = uploadHandle && bytesWritten && bytesWritten == upload.totalSize;
      break;
    case UPLOAD_FILE_ABORTED:
      resetUpload();
      break;
  }
}

void applyUpload(WebServer& web) {
  if (!onHomeWifi(web) || web.header(UploadHeader) != "1") {
    web.send(403, "text/plain", "Open the firmware page on the home Wi-Fi network.");
    return;
  }
  if (!gh::authorizeWeb(web, Realm, updatePassword.c_str())) {
    return;
  }
  if (!uploadComplete) {
    web.send(400, "text/plain", "Upload failed. Select an app image for this gateway that fits its OTA slot.");
    return;
  }

  const esp_err_t result = esp_ota_end(uploadHandle);
  uploadHandle = 0;
  if (result != ESP_OK || esp_ota_set_boot_partition(updatePartition) != ESP_OK) {
    web.send(400, "text/plain", "The firmware could not be validated or selected for boot.");
    return;
  }

  web.send(200, "text/plain", "Firmware installed. The gateway is restarting.");
  delay(500);
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  gh::prepareRelayMaintenanceRestart();
#endif
  ESP.restart();
}

}  // namespace

void gh::registerFirmwareUpdate(WebServer& web, Preferences& settings, bool settingsReady) {
  if (settingsReady) {
    updateSettings = &settings;
    updatePassword = settings.getString(PasswordKey);
  }

  const char* headers[] = {UploadHeader};
  web.collectHeaders(headers, 1);
  web.on(UpdatePath, HTTP_GET, [&web] {
    if (!onHomeWifi(web)) {
      web.send(403, "text/plain", "Firmware updates are available on home Wi-Fi.");
      return;
    }
    if (!authorizeWeb(web, Realm, updatePassword.c_str())) {
      return;
    }
    web.send_P(200, PSTR("text/html; charset=utf-8"), PSTR(R"HTML(
<!doctype html>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Firmware update</title>
<h1>Firmware update</h1>
<p>Select an app-only firmware image built for this gateway.</p>
<form id="update">
  <label>Firmware <input name="firmware" type="file" accept=".bin" required></label>
  <button>Install firmware</button>
</form>
<p id="status" role="status"></p>
<p><a href="/settings">Back to settings</a></p>
<script>
const form = document.getElementById('update');
const statusLine = document.getElementById('status');
form.addEventListener('submit', async (event) => {
  event.preventDefault();
  const button = form.querySelector('button');
  button.disabled = true;
  statusLine.textContent = 'Uploading firmware. Keep the gateway powered.';
  try {
    const response = await fetch('/firmware', {
      method: 'POST',
      headers: {'X-Greenhouse-Firmware': '1'},
      body: new FormData(form)
    });
    statusLine.textContent = await response.text();
    button.disabled = response.ok;
  } catch {
    statusLine.textContent = 'Connection lost. Check the gateway before retrying.';
    button.disabled = false;
  }
});
</script>
)HTML"));
  });
  web.on(UpdatePath, HTTP_POST, [&web] { applyUpload(web); }, [&web] { receiveUpload(web); });
}

bool gh::handleFirmwareUpdateCommand(const char* command) {
  if (strcmp(command, "OTA PASSWORD") != 0) {
    return false;
  }
  if (!updateSettings) {
    Serial.println("Firmware update settings unavailable.");
    return true;
  }
#ifdef GREENHOUSE_FIRMWARE_PULL
  if (!claimFirmwareWriter()) {
    Serial.println("Wait for the firmware update to finish before changing its password.");
    return true;
  }
#endif
  uint8_t randomBytes[16];
  esp_fill_random(randomBytes, sizeof(randomBytes));
  char password[2 * sizeof(randomBytes) + 1];
  for (size_t i = 0; i < sizeof(randomBytes); ++i) {
    snprintf(password + 2 * i, 3, "%02x", static_cast<unsigned>(randomBytes[i]));
  }
  if (updateSettings->putString(PasswordKey, password) == strlen(password)) {
    updatePassword = password;
    Serial.printf("Firmware update login: admin / %s\r\n", password);
  } else {
    Serial.println("Could not save firmware update password.");
  }
#ifdef GREENHOUSE_FIRMWARE_PULL
  mbedtls_platform_zeroize(password, sizeof(password));
  releaseFirmwareWriter();
#endif
  return true;
}

void gh::finishFirmwareUpdateRequest() {
  // WebServer parses and dispatches each upload inside one handleClient() call.
  resetUpload();
}

#ifdef GREENHOUSE_FIRMWARE_PULL
bool gh::claimFirmwareWriter() {
  return !firmwareWriterBusy.exchange(true);
}

void gh::releaseFirmwareWriter() {
  firmwareWriterBusy = false;
}

bool gh::firmwareUpdatePasswordMatches(const String& password) {
  return !updatePassword.isEmpty() && password.length() == updatePassword.length() &&
         mbedtls_ct_memcmp(password.c_str(), updatePassword.c_str(), password.length()) == 0;
}

bool gh::stageFirmwareUpdatePassword(uint32_t address, const char* password) {
  PendingPassword pending{};
  pending.partitionAddress = address;
  if (!updateSettings || !*password || strlcpy(pending.value, password, sizeof(pending.value)) >= sizeof(pending.value)) {
    mbedtls_platform_zeroize(&pending, sizeof(pending));
    return false;
  }
  const bool saved = updateSettings->putBytes(PendingPasswordKey, &pending, sizeof(pending)) == sizeof(pending);
  mbedtls_platform_zeroize(&pending, sizeof(pending));
  return saved;
}

void gh::discardStagedFirmwareUpdatePassword() {
  if (updateSettings) updateSettings->remove(PendingPasswordKey);
}
#endif

void gh::confirmFirmwareBoot(bool storageReady) {
  const auto* running = esp_ota_get_running_partition();
  esp_ota_img_states_t state;
  if (esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
    if (!storageReady) {
      Serial.println("Firmware startup check failed. Rolling back if a previous image is available.");
      esp_ota_mark_app_invalid_rollback_and_reboot();
      return;
    }
    if (esp_ota_mark_app_valid_cancel_rollback() != ESP_OK) return;
  }
#ifdef GREENHOUSE_FIRMWARE_PULL
  if (storageReady) adoptStagedPassword(running->address);
#endif
}
#endif
