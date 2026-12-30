#if defined(GREENHOUSE_BLE_SENSOR) || defined(GREENHOUSE_LORA_RELAY)

#include "BleThermometers.h"

#include <atomic>
#ifdef GREENHOUSE_RELAY_MAINTENANCE
#include <NimBLEDevice.h>
#else
#include <esp_bt.h>
#include <esp_bt_main.h>
#include <esp_gap_ble_api.h>
#include <esp_wifi.h>
#endif

#if !defined(GREENHOUSE_RELAY_MAINTENANCE) || defined(GREENHOUSE_UNIT_C6L)
// Arduino releases the controller memory at startup unless Bluetooth is in use.
extern "C" bool btInUse() {
  return true;
}
#endif

namespace {

constexpr uint16_t XiaomiService = 0xfe95;
constexpr uint16_t MjHtV1Model = 0x01aa;
gh::BleThermometer discovered[gh::BleDiscoveryCapacity];
uint8_t followedAddress[6]{};
portMUX_TYPE discoveryLock = portMUX_INITIALIZER_UNLOCKED;
std::atomic<gh::BleScanState> scanState{gh::BleScanState::Starting};
#ifndef GREENHOUSE_RELAY_MAINTENANCE
esp_ble_scan_params_t scanParams{};
#endif

uint16_t littleEndian16(const uint8_t* bytes) {
  return static_cast<uint16_t>(bytes[0]) | (static_cast<uint16_t>(bytes[1]) << 8);
}

void setTemperature(gh::BleThermometer& sample, int32_t value) {
  if (value >= -5500 && value <= 12500) {
    sample.temperature = value;
  }
}

void setHumidity(gh::BleThermometer& sample, uint32_t value) {
  if (value <= 10000) {
    sample.humidity = value;
  }
}

bool readXiaomi(const uint8_t* data, size_t size, gh::BleThermometer& sample) {
  if (size < 5 || littleEndian16(data + 2) != MjHtV1Model) {
    return false;
  }
  const uint16_t flags = littleEndian16(data);
  sample.detected = true;
  sample.encrypted = flags & 0x08;
  if (sample.encrypted || !(flags & 0x40)) {
    return true;
  }

  const size_t offset = 5 + ((flags & 0x10) ? 6 : 0) + ((flags & 0x20) ? 1 : 0);
  if (offset > size) {
    return false;
  }
  for (size_t cursor = offset; cursor < size;) {
    if (size - cursor < 3) {
      return false;
    }
    const uint16_t type = littleEndian16(data + cursor);
    const uint8_t length = data[cursor + 2];
    cursor += 3;
    if (length > size - cursor) {
      return false;
    }
    const uint8_t* value = data + cursor;
    if ((type == 0x1004 && length == 2) || (type == 0x100d && length == 4)) {
      setTemperature(sample, static_cast<int16_t>(littleEndian16(value)) * 10);
    }
    if (type == 0x1006 && length == 2) {
      setHumidity(sample, littleEndian16(value) * 10UL);
    } else if (type == 0x100d && length == 4) {
      setHumidity(sample, littleEndian16(value + 2) * 10UL);
    } else if (type == 0x100a && length == 1 && value[0] <= 100) {
      sample.batteryPercent = value[0];
    }
    cursor += length;
  }
  return true;
}

void rememberAdvertisement(const gh::BleThermometer& observation) {
  portENTER_CRITICAL(&discoveryLock);
  gh::BleThermometer* slot = nullptr;
  for (auto& device : discovered) {
    if (memcmp(device.address, observation.address, sizeof(device.address)) == 0) {
      slot = &device;
      break;
    }
    if (!device.detected ||
        (memcmp(device.address, followedAddress, sizeof(device.address)) != 0 &&
         (!slot || observation.seenAt - device.seenAt > observation.seenAt - slot->seenAt))) {
      slot = &device;
    }
  }
  if (slot) {
    if (memcmp(slot->address, observation.address, sizeof(slot->address)) != 0) {
      *slot = observation;
    }
    slot->seenAt = observation.seenAt;
    slot->rssi = observation.rssi;
    slot->encrypted = observation.encrypted;
    if (observation.temperature != gh::InvalidTemperature) {
      slot->temperature = observation.temperature;
      slot->temperatureAt = observation.seenAt;
    }
    if (observation.humidity != gh::InvalidHumidity) {
      slot->humidity = observation.humidity;
      slot->humidityAt = observation.seenAt;
    }
    if (observation.batteryPercent != gh::UnknownBatteryPercent) {
      slot->batteryPercent = observation.batteryPercent;
    }
  }
  portEXIT_CRITICAL(&discoveryLock);
}

#ifdef GREENHOUSE_RELAY_MAINTENANCE
#ifdef GREENHOUSE_UNIT_C6L
class RelayBleCallbacks final : public NimBLEScanCallbacks {
  void onResult(const NimBLEAdvertisedDevice* device) override {
    const auto& payload = device->getPayload();
    gh::BleThermometer observation;
    if (!gh::readBleAdvertisement(payload.data(), payload.size(), observation)) return;
    const auto address = device->getAddress();
    const auto* native = address.getBase()->val;
#else
class RelayBleCallbacks final : public NimBLEAdvertisedDeviceCallbacks {
  void onResult(NimBLEAdvertisedDevice* device) override {
    gh::BleThermometer observation;
    if (!gh::readBleAdvertisement(device->getPayload(), device->getPayloadLength(), observation)) return;
    const auto address = device->getAddress();
    const auto* native = address.getNative();
#endif
    // GAP stores this address least-significant byte first; the saved address uses display order.
    for (size_t i = 0; i < sizeof(observation.address); ++i) {
      observation.address[i] = native[sizeof(observation.address) - 1 - i];
    }
    observation.seenAt = millis();
    const int rssi = device->getRSSI();
    observation.rssi = gh::validRssi(rssi) ? rssi : gh::UnknownRssi;
    rememberAdvertisement(observation);
  }
};

RelayBleCallbacks relayBleCallbacks;
#else
void scanEvent(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t* info) {
  if (event == ESP_GAP_BLE_SCAN_PARAM_SET_COMPLETE_EVT) {
    if (info->scan_param_cmpl.status != ESP_BT_STATUS_SUCCESS || esp_ble_gap_start_scanning(0) != ESP_OK) {
      scanState = gh::BleScanState::Failed;
    }
  } else if (event == ESP_GAP_BLE_SCAN_START_COMPLETE_EVT) {
    scanState = info->scan_start_cmpl.status == ESP_BT_STATUS_SUCCESS
                    ? gh::BleScanState::Scanning : gh::BleScanState::Failed;
  } else if (event == ESP_GAP_BLE_SCAN_RESULT_EVT &&
             info->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_RES_EVT) {
    const auto& result = info->scan_rst;
    gh::BleThermometer observation;
    if (gh::readBleAdvertisement(result.ble_adv, result.adv_data_len, observation)) {
      memcpy(observation.address, result.bda, sizeof(observation.address));
      observation.seenAt = millis();
      observation.rssi = gh::validRssi(result.rssi) ? result.rssi : gh::UnknownRssi;
      rememberAdvertisement(observation);
    }
  }
}

bool bleInitStep(const char* step, esp_err_t result) {
  if (result == ESP_OK) {
    return true;
  }
  scanState = gh::BleScanState::Failed;
  Serial.printf("Bluetooth %s: %s\n", step, esp_err_to_name(result));
  return false;
}

bool startBleHost() {
  if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_UNINITIALIZED &&
      !bleInitStep("host init", esp_bluedroid_init())) return false;
  return bleInitStep("host enable", esp_bluedroid_enable()) &&
         bleInitStep("scanner registration", esp_ble_gap_register_callback(scanEvent)) &&
         bleInitStep("scan parameters", esp_ble_gap_set_scan_params(&scanParams));
}

#endif

}  // namespace

bool gh::readBleAdvertisement(const uint8_t* data, size_t size, BleThermometer& observation) {
  for (size_t cursor = 0; cursor < size;) {
    const uint8_t length = data[cursor++];
    if (!length || length > size - cursor) {
      return false;
    }
    if (data[cursor] == 0x16 && length >= 3) {
      const uint16_t service = littleEndian16(data + cursor + 1);
      BleThermometer sample;
      if (service == XiaomiService && readXiaomi(data + cursor + 3, length - 3, sample)) {
        observation = sample;
        return true;
      }
    }
    cursor += length;
  }
  return false;
}

void gh::startBleScan() {
#ifdef GREENHOUSE_RELAY_MAINTENANCE
#ifdef GREENHOUSE_UNIT_C6L
  if (!NimBLEDevice::init("")) {
    scanState = BleScanState::Failed;
    Serial.println("Bluetooth initialization failed");
    return;
  }
#else
  NimBLEDevice::init("");
#endif
  auto* scan = NimBLEDevice::getScan();
#ifdef GREENHOUSE_UNIT_C6L
  scan->setScanCallbacks(&relayBleCallbacks, true);
#else
  scan->setAdvertisedDeviceCallbacks(&relayBleCallbacks, true);
#endif
  scan->setActiveScan(false);
  scan->setInterval(100);
  scan->setWindow(50);
  scan->setMaxResults(0);
#ifdef GREENHOUSE_UNIT_C6L
  scanState = scan->start(0) ? BleScanState::Scanning : BleScanState::Failed;
#else
  scanState = scan->start(0, nullptr, false) ? BleScanState::Scanning : BleScanState::Failed;
#endif
#else
#ifndef GREENHOUSE_LORA_RELAY
  if (!bleInitStep("Wi-Fi modem sleep", esp_wifi_set_ps(WIFI_PS_MIN_MODEM))) {
    return;
  }
#endif
  esp_bt_controller_config_t config = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
  config.mode = ESP_BT_MODE_BLE;
  esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);
  scanParams.scan_type = BLE_SCAN_TYPE_PASSIVE;
  scanParams.own_addr_type = BLE_ADDR_TYPE_PUBLIC;
  scanParams.scan_filter_policy = BLE_SCAN_FILTER_ALLOW_ALL;
  scanParams.scan_interval = 160;
  scanParams.scan_window = 80;
  scanParams.scan_duplicate = BLE_SCAN_DUPLICATE_DISABLE;
  if (bleInitStep("controller init", esp_bt_controller_init(&config)) &&
      bleInitStep("controller enable", esp_bt_controller_enable(ESP_BT_MODE_BLE))) {
    startBleHost();
  }
#endif
}

gh::BleScanState gh::bleScanState() {
  return scanState.load();
}

void gh::followBleThermometer(const uint8_t* address) {
  portENTER_CRITICAL(&discoveryLock);
  memcpy(followedAddress, address, sizeof(followedAddress));
  portEXIT_CRITICAL(&discoveryLock);
}

bool gh::readBleThermometer(const uint8_t* address, BleThermometer& result) {
  bool found = false;
  portENTER_CRITICAL(&discoveryLock);
  for (const auto& device : discovered) {
    if (device.detected && memcmp(device.address, address, sizeof(device.address)) == 0) {
      result = device;
      found = true;
      break;
    }
  }
  portEXIT_CRITICAL(&discoveryLock);
  return found;
}

void gh::nearbyBleThermometers(BleThermometer (&devices)[BleDiscoveryCapacity]) {
  portENTER_CRITICAL(&discoveryLock);
  memcpy(devices, discovered, sizeof(discovered));
  portEXIT_CRITICAL(&discoveryLock);
}

#endif
