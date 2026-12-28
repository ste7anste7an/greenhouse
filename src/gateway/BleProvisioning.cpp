#include "BleProvisioning.h"

#ifdef GREENHOUSE_BLE_PROVISIONING
#include <Arduino.h>
#include <atomic>
#include <esp_wifi.h>
#include <mbedtls/platform_util.h>
#include <wifi_provisioning/manager.h>
#include <wifi_provisioning/scheme_ble.h>

namespace {

constexpr uint32_t SetupRequested = 0xb14822d5;
constexpr uint32_t SetupTimeoutMs = 180000;
RTC_NOINIT_ATTR uint32_t setupRequest;

struct Events {
  std::atomic<bool> connected{false};
  std::atomic<bool> rejected{false};
  std::atomic<bool> ended{false};
};

void onProvisioning(void* context, wifi_prov_cb_event_t event, void*) {
  auto& state = *static_cast<Events*>(context);
  if (event == WIFI_PROV_CRED_SUCCESS) {
    state.connected = true;
  } else if (event == WIFI_PROV_CRED_FAIL) {
    state.rejected = true;
  } else if (event == WIFI_PROV_END) {
    state.ended = true;
  }
}

}  // namespace

bool gh::handleBleProvisioningCommand(const char* command) {
  if (strcmp(command, "BLE SETUP") != 0) {
    return false;
  }
  setupRequest = SetupRequested;
  Serial.println("Restarting for Bluetooth Wi-Fi setup.");
  Serial.flush();
  ESP.restart();
  return true;
}

bool gh::runBleProvisioningIfRequested(const char* serviceName, ProvisionedWifi& wifi) {
  const bool requested = esp_reset_reason() == ESP_RST_SW && setupRequest == SetupRequested;
  setupRequest = 0;
  if (!requested) {
    return false;
  }

  Events state;
  wifi_prov_mgr_config_t config{};
  config.scheme = wifi_prov_scheme_ble;
  config.scheme_event_handler = WIFI_PROV_EVENT_HANDLER_NONE;
  config.app_event_handler = {onProvisioning, &state};
  if (wifi_prov_mgr_init(config) != ESP_OK) {
    Serial.println("Could not initialize Bluetooth Wi-Fi setup.");
    return true;
  }

  char proof[9];
  snprintf(proof, sizeof(proof), "%08lx", static_cast<unsigned long>(esp_random()));
  const esp_err_t started = wifi_prov_mgr_start_provisioning(WIFI_PROV_SECURITY_1, proof, serviceName, nullptr);
  if (started != ESP_OK) {
    Serial.printf("Could not start Bluetooth Wi-Fi setup: %s\r\n", esp_err_to_name(started));
    wifi_prov_mgr_deinit();
    mbedtls_platform_zeroize(proof, sizeof(proof));
    return true;
  }

  Serial.printf("Bluetooth Wi-Fi setup: %s, code %s (expires in 3 minutes)\r\n", serviceName, proof);
  const uint32_t start = millis();
  uint32_t failureAt = 0;
  bool resetPending = false;
  while (!state.ended && millis() - start < SetupTimeoutMs) {
    if (state.rejected.exchange(false)) {
      failureAt = millis();
      resetPending = true;
      Serial.println("Bluetooth Wi-Fi setup could not join the network.");
    }
    // Give the phone time to receive the error, then let it submit new credentials.
    if (resetPending && millis() - failureAt >= 5000) {
      wifi_prov_mgr_reset_sm_state_on_failure();
      resetPending = false;
    }
    delay(50);
  }

  bool provisioned = false;
  if (state.connected) {
    wifi_config_t station{};
    if (esp_wifi_get_config(WIFI_IF_STA, &station) == ESP_OK &&
        station.sta.ssid[0] && strnlen(reinterpret_cast<const char*>(station.sta.password),
                                     sizeof(station.sta.password)) < sizeof(wifi.password)) {
      memcpy(wifi.ssid, station.sta.ssid, sizeof(station.sta.ssid));
      memcpy(wifi.password, station.sta.password, sizeof(station.sta.password));
      provisioned = true;
    }
    mbedtls_platform_zeroize(&station, sizeof(station));
  }
  wifi_prov_mgr_deinit();
  mbedtls_platform_zeroize(proof, sizeof(proof));
  esp_wifi_set_storage(WIFI_STORAGE_RAM);
  if (!provisioned) {
    Serial.println("Bluetooth Wi-Fi setup ended without new credentials.");
  }
  return true;
}
#endif
