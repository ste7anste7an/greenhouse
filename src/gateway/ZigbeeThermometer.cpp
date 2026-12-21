#include "ZigbeeThermometer.h"

#ifdef GREENHOUSE_ZIGBEE_SENSOR
#include <atomic>
#include <esp_coexist.h>
#include <esp_zigbee_core.h>
#include <aps/esp_zigbee_aps.h>

namespace {

using gh::ZigbeeReading;
using gh::ZigbeeState;
constexpr uint8_t Endpoint = 1;
constexpr uint16_t HomeAutomation = 0x0104;
constexpr uint16_t Basic = 0x0000;
constexpr uint16_t ModelIdentifier = 0x0005;
constexpr uint16_t Power = 0x0001;
constexpr uint16_t Temperature = 0x0402;
constexpr uint16_t Pressure = 0x0403;
constexpr uint16_t Humidity = 0x0405;
constexpr char AqaraModel[] = "lumi.weather";

std::atomic<ZigbeeState> state{ZigbeeState::Idle};
std::atomic<uint8_t> networkChannel{0};
std::atomic<uint32_t> pairingUntil{0};
std::atomic<bool> deviceAnnounced{false};
std::atomic<bool> traceEnabled{false};
QueueHandle_t reports;
uint32_t channelMask;
uint8_t selected[8]{};
ZigbeeReading latest;
ZigbeeReading candidate;
bool candidateVerified;
uint16_t announcedAddress = UINT16_MAX;
uint8_t announcedIeee[8]{};
uint16_t lastQueried = UINT16_MAX;
uint32_t queriedAt;

void clearPairingCandidate() {
  xQueueReset(reports);
  candidate = {};
  candidateVerified = false;
  deviceAnnounced = false;
  announcedAddress = UINT16_MAX;
  memset(announcedIeee, 0, sizeof(announcedIeee));
  lastQueried = UINT16_MAX;
}

uint16_t little16(const uint8_t* value) {
  return value[0] | (static_cast<uint16_t>(value[1]) << 8);
}

uint32_t little32(const uint8_t* value) {
  return little16(value) | (static_cast<uint32_t>(little16(value + 2)) << 16);
}

// Widths of fixed-size ZCL scalar types used by the Aqara payload, including
// the counters and status fields that can precede a measurement.
size_t scalarSize(uint8_t type) {
  if ((type >= 0x08 && type <= 0x0f) ||
      (type >= 0x18 && type <= 0x2f)) {
    return (type & 7) + 1;
  }
  switch (type) {
    case 0x10:
    case 0x30: return 1;
    case 0x31:
    case 0x38: return 2;
    case 0x39: return 4;
    case 0x3a:
    case 0xf0: return 8;
    default: return 0;
  }
}

bool temperature(ZigbeeReading& reading, int16_t value) {
  if (!gh::validTemperature(value)) {
    return false;
  }
  reading.temperature = value;
  reading.temperatureAt = millis();
  return true;
}

bool humidity(ZigbeeReading& reading, uint16_t value) {
  if (value > 10000) {
    return false;
  }
  reading.humidity = value;
  return true;
}

bool pressure(ZigbeeReading& reading, uint32_t tenths) {
  if (tenths < 3000 || tenths > 12000) {
    return false;
  }
  reading.pressure = tenths;
  return true;
}

bool battery(ZigbeeReading& reading, uint16_t mv) {
  if (mv < 1500 || mv > 3600) {
    return false;
  }
  reading.batteryMv = mv;
  // Approximate charge for this model using its observed 2850–3000 mV range.
  reading.batteryPercent = constrain((static_cast<int>(mv) - 2850) * 100 / 150, 0, 100);
  return true;
}

bool decodeAqara(ZigbeeReading& reading, const uint8_t* data, size_t remaining) {
  bool updated = false;
  while (remaining >= 2) {
    const uint8_t tag = data[0];
    const uint8_t type = data[1];
    const size_t width = scalarSize(type);
    if (!width || width > remaining - 2) {
      break;
    }
    const uint8_t* value = data + 2;
    if (tag == 1 && type == 0x21) {
      updated |= battery(reading, little16(value));
    } else if (tag == 100 && type == 0x29) {
      updated |= temperature(reading, static_cast<int16_t>(little16(value)));
    } else if (tag == 101 && type == 0x21) {
      updated |= humidity(reading, little16(value));
    } else if (tag == 102 && (type == 0x23 || type == 0x2b)) {
      const uint32_t pa = little32(value);
      if (pa <= 120000) {
        updated |= pressure(reading, (pa + 5) / 10);
      }
    }
    data += width + 2;
    remaining -= width + 2;
  }
  return updated;
}

bool decodeAttribute(ZigbeeReading& reading, uint16_t cluster, uint16_t id,
                     uint8_t type, const uint8_t* value, size_t width, bool& matchesModel) {
  if (cluster == Basic) {
    if (id == ModelIdentifier && type == 0x42 && width == sizeof(AqaraModel) - 1) {
      matchesModel |= memcmp(value, AqaraModel, width) == 0;
    }
    return id == 0xff01 && (type == 0x41 || type == 0x42) && decodeAqara(reading, value, width);
  }
  if (cluster == Power && type == 0x20) {
    if (id == 0x20) {
      return battery(reading, value[0] * 100);
    }
    if (id == 0x21 && value[0] <= 200) {
      reading.batteryPercent = (value[0] + 1) / 2;
      return true;
    }
  }
  if (id == 0) {
    if (cluster == Temperature && type == 0x29) {
      return temperature(reading, static_cast<int16_t>(little16(value)));
    }
    if (cluster == Humidity && type == 0x21) {
      return humidity(reading, little16(value));
    }
    if (cluster == Pressure && type == 0x29) {
      return pressure(reading, static_cast<uint32_t>(little16(value)) * 10);
    }
  }
  return false;
}

bool decodeFrame(const esp_zb_apsde_data_ind_t& frame, ZigbeeReading& reading, bool& matchesModel) {
  const uint8_t* data = frame.asdu;
  const size_t length = frame.asdu_length;
  if (!data || length < 3 || (data[0] & 0x03) != 0) {
    return false;
  }
  const size_t commandOffset = (data[0] & 0x04) ? 4 : 2;
  if (commandOffset >= length) {
    return false;
  }
  const uint8_t command = data[commandOffset];
  if (command != 0x0a && command != 0x01) {  // Report Attributes or Read Attributes Response
    return false;
  }
  bool updated = false;
  size_t offset = commandOffset + 1;
  while (length - offset >= 3) {
    const uint16_t id = little16(data + offset);
    offset += 2;
    if (command == 0x01 && data[offset++] != 0) {
      continue;
    }
    if (offset == length) {
      break;
    }
    const uint8_t type = data[offset++];
    size_t width = scalarSize(type);
    if ((type == 0x41 || type == 0x42) && offset < length) {
      width = data[offset++];
      if (width == 0xff) {
        continue;
      }
    } else if (!width) {
      break;
    }
    if (width > length - offset) {
      break;
    }
    updated |= decodeAttribute(reading, frame.cluster_id, id, type, data + offset, width, matchesModel);
    offset += width;
  }
  return updated;
}

void readModel(uint16_t address) {
  const uint32_t now = millis();
  if (address == lastQueried && now - queriedAt < 2000) {
    return;
  }
  lastQueried = address;
  queriedAt = now;
  uint16_t model = ModelIdentifier;
  esp_zb_zcl_read_attr_cmd_t request{};
  request.zcl_basic_cmd.dst_addr_u.addr_short = address;
  request.zcl_basic_cmd.dst_endpoint = Endpoint;
  request.zcl_basic_cmd.src_endpoint = Endpoint;
  request.address_mode = ESP_ZB_APS_ADDR_MODE_16_ENDP_PRESENT;
  request.clusterID = Basic;
  request.attr_number = 1;
  request.attr_field = &model;
  const uint8_t transaction = esp_zb_zcl_read_attr_cmd_req(&request);
  if (traceEnabled) {
    Serial.printf("Zigbee model request to 0x%04x, transaction %u\r\n", address, transaction);
  }
}

void retryModel(uint8_t remaining) {
  if (gh::zigbeePairingOpen() && !candidateVerified && announcedAddress != UINT16_MAX) {
    readModel(announcedAddress);
    if (remaining > 1) {
      esp_zb_scheduler_alarm(retryModel, remaining - 1, 3000);
    }
  }
}

bool resolveIeee(uint16_t address, uint8_t (&ieee)[8]) {
  if (esp_zb_ieee_address_by_short(address, ieee) == ESP_OK && gh::hasZigbeeSensor(ieee)) {
    return true;
  }
  if (address != announcedAddress || !gh::hasZigbeeSensor(announcedIeee)) {
    return false;
  }
  memcpy(ieee, announcedIeee, sizeof(ieee));
  return true;
}

bool awaitingModel(const uint8_t (&ieee)[8]) {
  return gh::zigbeePairingOpen() && memcmp(ieee, selected, sizeof(ieee)) != 0 &&
         (!candidateVerified || memcmp(ieee, candidate.ieee, sizeof(ieee)) == 0);
}

void verifyCandidate(const uint8_t (&ieee)[8]) {
  if (!awaitingModel(ieee)) {
    return;
  }
  if (memcmp(ieee, candidate.ieee, sizeof(ieee)) != 0) {
    candidate = {};
    memcpy(candidate.ieee, ieee, sizeof(ieee));
  }
  if (!candidateVerified) {
    Serial.println("Zigbee confirmed model lumi.weather");
  }
  candidateVerified = true;
  xQueueOverwrite(reports, &candidate);
}

bool fromSelectedSensor(const uint8_t (&ieee)[8]) {
  return gh::hasZigbeeSensor(ieee) && memcmp(ieee, selected, sizeof(ieee)) == 0;
}

ZigbeeReading snapshot(const uint8_t (&ieee)[8]) {
  if (fromSelectedSensor(ieee)) {
    return latest;
  }
  return memcmp(ieee, candidate.ieee, sizeof(ieee)) == 0 ? candidate : ZigbeeReading{};
}

void publish(ZigbeeReading& reading, const uint8_t (&ieee)[8], uint16_t address, bool updated, bool matchesModel) {
  if (!updated && !matchesModel) {
    return;
  }
  memcpy(reading.ieee, ieee, sizeof(ieee));
  reading.lastReport = millis();
  if (fromSelectedSensor(ieee)) {
    latest = reading;
    if (!candidateVerified || !gh::zigbeePairingOpen()) {
      xQueueOverwrite(reports, &latest);
    }
  } else {
    candidate = reading;
    if (matchesModel) {
      verifyCandidate(ieee);
    } else if (candidateVerified) {
      xQueueOverwrite(reports, &candidate);
    } else if (address != UINT16_MAX) {
      readModel(address);
    }
  }
}

void handleAttribute(const esp_zb_zcl_addr_t& source, uint8_t srcEndpoint, uint8_t dstEndpoint,
                     uint16_t cluster, const esp_zb_zcl_attribute_t& attribute) {
  if (srcEndpoint != Endpoint || (dstEndpoint != Endpoint && dstEndpoint != 0xff) ||
      !attribute.data.value || !attribute.data.size) {
    return;
  }
  uint8_t ieee[8]{};
  uint16_t address = UINT16_MAX;
  if (source.addr_type == ESP_ZB_ZCL_ADDR_TYPE_IEEE) {
    memcpy(ieee, source.u.ieee_addr, sizeof(ieee));
  } else if (source.addr_type == ESP_ZB_ZCL_ADDR_TYPE_SHORT) {
    address = source.u.short_addr;
    if (!resolveIeee(address, ieee)) {
      return;
    }
  }
  if (!gh::hasZigbeeSensor(ieee) || (!fromSelectedSensor(ieee) && !awaitingModel(ieee))) {
    return;
  }

  const auto type = attribute.data.type;
  const auto* value = static_cast<const uint8_t*>(attribute.data.value);
  if (traceEnabled) {
    Serial.printf("Zigbee attribute cluster=0x%04x id=0x%04x type=0x%02x bytes=%u\r\n",
                  cluster, attribute.id, type, attribute.data.size);
  }
  size_t width = scalarSize(type);
  if (type == 0x41 || type == 0x42) {
    // The Zigbee SDK supplies ZCL strings with a length byte before the value.
    width = *value++;
    if (width == 0xff) {
      return;
    }
  }
  if (!width || width > attribute.data.size) {
    return;
  }

  ZigbeeReading reading = snapshot(ieee);
  bool matchesModel = false;
  const bool updated = decodeAttribute(reading, cluster, attribute.id, type, value, width, matchesModel);
  publish(reading, ieee, address, updated, matchesModel);
}

esp_err_t handleZcl(esp_zb_core_action_callback_id_t action, const void* message) {
  if (!message) {
    return ESP_OK;
  }
  if (action == ESP_ZB_CORE_REPORT_ATTR_CB_ID) {
    const auto& report = *static_cast<const esp_zb_zcl_report_attr_message_t*>(message);
    if (report.status == ESP_ZB_ZCL_STATUS_SUCCESS) {
      handleAttribute(report.src_address, report.src_endpoint, report.dst_endpoint, report.cluster, report.attribute);
    }
  } else if (action == ESP_ZB_CORE_CMD_READ_ATTR_RESP_CB_ID) {
    const auto& response = *static_cast<const esp_zb_zcl_cmd_read_attr_resp_message_t*>(message);
    if (response.info.status == ESP_ZB_ZCL_STATUS_SUCCESS) {
      for (auto* variable = response.variables; variable; variable = variable->next) {
        if (variable->status == ESP_ZB_ZCL_STATUS_SUCCESS) {
          handleAttribute(response.info.src_address, response.info.src_endpoint,
                          response.info.dst_endpoint, response.info.cluster, variable->attribute);
        }
      }
    }
  }
  return ESP_OK;
}

void printTracePayload(const uint8_t* payload, size_t length) {
  if (!payload) {
    return;
  }
  constexpr char Prefix[] = "  payload:";
  constexpr char Hex[] = "0123456789ABCDEF";
  constexpr size_t BytesPerLine = 48;
  char line[sizeof(Prefix) - 1 + BytesPerLine * 3 + 2];
  memcpy(line, Prefix, sizeof(Prefix) - 1);
  while (length) {
    const size_t count = min(length, BytesPerLine);
    char* out = line + sizeof(Prefix) - 1;
    for (size_t index = 0; index < count; ++index) {
      const uint8_t byte = *payload++;
      *out++ = ' ';
      *out++ = Hex[byte >> 4];
      *out++ = Hex[byte & 0x0f];
    }
    *out++ = '\r';
    *out++ = '\n';
    Serial.write(reinterpret_cast<const uint8_t*>(line), out - line);
    length -= count;
  }
}

bool receive(esp_zb_apsde_data_ind_t frame) {
  if (traceEnabled && frame.profile_id == HomeAutomation &&
      (frame.cluster_id == Basic || frame.cluster_id == Temperature || frame.cluster_id == Humidity ||
       frame.cluster_id == Pressure || frame.cluster_id == Power)) {
    Serial.printf("Zigbee frame from 0x%04x cluster=0x%04x endpoint=%u/%u status=%u security=%u LQI=%d bytes=%lu\r\n",
                  frame.src_short_addr, frame.cluster_id, frame.src_endpoint, frame.dst_endpoint,
                  frame.status, frame.security_status, frame.lqi, static_cast<unsigned long>(frame.asdu_length));
    printTracePayload(frame.asdu, frame.asdu_length);
  }
  if (frame.status != 0 || !frame.security_status || frame.profile_id != HomeAutomation ||
      frame.src_endpoint != Endpoint || (frame.dst_endpoint != Endpoint && frame.dst_endpoint != 0xff)) {
    return false;
  }
  uint8_t ieee[8]{};
  if (!resolveIeee(frame.src_short_addr, ieee) || (!fromSelectedSensor(ieee) && !awaitingModel(ieee))) {
    return false;
  }
  ZigbeeReading reading = snapshot(ieee);
  bool matchesModel = false;
  const bool updated = decodeFrame(frame, reading, matchesModel);
  reading.lqi = constrain(frame.lqi, 0, 255);
  publish(reading, ieee, frame.src_short_addr, updated, matchesModel);
  return false;  // Let the stack handle protocol responses.
}

void commission(uint8_t mode) {
  if (esp_zb_bdb_start_top_level_commissioning(mode) != ESP_OK) {
    state = ZigbeeState::Failed;
  }
}

void zigbeeTask(void*) {
  esp_zb_cfg_t config{};
  config.esp_zb_role = ESP_ZB_DEVICE_TYPE_COORDINATOR;
  config.nwk_cfg.zczr_cfg.max_children = 4;
  esp_zb_init(&config);
  esp_zb_basic_cluster_cfg_t basic{};
  basic.zcl_version = ESP_ZB_ZCL_BASIC_ZCL_VERSION_DEFAULT_VALUE;
  basic.power_source = ESP_ZB_ZCL_BASIC_POWER_SOURCE_DC_SOURCE;
  auto* clusters = esp_zb_zcl_cluster_list_create();
  esp_zb_cluster_list_add_basic_cluster(clusters, esp_zb_basic_cluster_create(&basic), ESP_ZB_ZCL_CLUSTER_SERVER_ROLE);
  constexpr uint8_t Client = ESP_ZB_ZCL_CLUSTER_CLIENT_ROLE;
  esp_zb_cluster_list_add_basic_cluster(clusters, esp_zb_zcl_attr_list_create(Basic), Client);
  esp_zb_cluster_list_add_power_config_cluster(clusters, esp_zb_zcl_attr_list_create(Power), Client);
  esp_zb_cluster_list_add_temperature_meas_cluster(clusters, esp_zb_temperature_meas_cluster_create(nullptr), Client);
  esp_zb_cluster_list_add_humidity_meas_cluster(clusters, esp_zb_humidity_meas_cluster_create(nullptr), Client);
  esp_zb_cluster_list_add_pressure_meas_cluster(clusters, esp_zb_zcl_attr_list_create(Pressure), Client);
  auto* endpoints = esp_zb_ep_list_create();
  esp_zb_endpoint_config_t endpoint{};
  endpoint.endpoint = Endpoint;
  endpoint.app_profile_id = HomeAutomation;
  endpoint.app_device_id = ESP_ZB_HA_COMBINED_INTERFACE_DEVICE_ID;
  esp_zb_aps_data_indication_handler_register(receive);
  esp_zb_core_action_handler_register(handleZcl);
  if (esp_zb_ep_list_add_ep(endpoints, clusters, endpoint) == ESP_OK &&
      esp_zb_device_register(endpoints) == ESP_OK &&
      esp_zb_set_primary_network_channel_set(channelMask) == ESP_OK && esp_zb_start(false) == ESP_OK) {
    esp_zb_stack_main_loop();
  }
  state = ZigbeeState::Failed;
  vTaskDelete(nullptr);
}

}  // namespace

extern "C" void esp_zb_app_signal_handler(esp_zb_app_signal_t* signal) {
  switch (*signal->p_app_signal) {
    case ESP_ZB_ZDO_SIGNAL_SKIP_STARTUP:
      commission(ESP_ZB_BDB_MODE_INITIALIZATION);
      break;
    case ESP_ZB_BDB_SIGNAL_DEVICE_FIRST_START:
    case ESP_ZB_BDB_SIGNAL_DEVICE_REBOOT:
      if (signal->esp_err_status != ESP_OK) {
        state = ZigbeeState::Failed;
      } else if (esp_zb_bdb_is_factory_new()) {
        commission(ESP_ZB_BDB_MODE_NETWORK_FORMATION);
      } else {
        networkChannel = esp_zb_get_current_channel();
        state = ZigbeeState::Ready;
        Serial.printf("Zigbee network restored on channel %u\r\n", networkChannel.load());
      }
      break;
    case ESP_ZB_BDB_SIGNAL_FORMATION:
      state = signal->esp_err_status == ESP_OK ? ZigbeeState::Ready : ZigbeeState::Failed;
      if (state == ZigbeeState::Ready) {
        networkChannel = esp_zb_get_current_channel();
        Serial.printf("Zigbee network formed on channel %u\r\n", networkChannel.load());
      }
      break;
    case ESP_ZB_ZDO_SIGNAL_DEVICE_ANNCE:
      if (gh::zigbeePairingOpen() && signal->esp_err_status == ESP_OK) {
        const auto* device = static_cast<const esp_zb_zdo_signal_device_annce_params_t*>(
            esp_zb_app_signal_get_params(signal->p_app_signal));
        if (device && awaitingModel(device->ieee_addr)) {
          announcedAddress = device->device_short_addr;
          memcpy(announcedIeee, device->ieee_addr, sizeof(announcedIeee));
          Serial.printf("Zigbee device announced at 0x%04x, reading model\r\n", announcedAddress);
          readModel(announcedAddress);
          if (!deviceAnnounced.exchange(true)) {
            esp_zb_scheduler_alarm(retryModel, 3, 3000);
          }
        }
      }
      break;
    case ESP_ZB_NWK_SIGNAL_PERMIT_JOIN_STATUS: {
      const auto* duration = static_cast<const uint8_t*>(esp_zb_app_signal_get_params(signal->p_app_signal));
      if (signal->esp_err_status == ESP_OK && duration) {
        Serial.printf("Zigbee channel %u allows joining for %u seconds\r\n",
                      esp_zb_get_current_channel(), *duration);
      }
      break;
    }
    default:
      break;
  }
}

namespace gh {

bool hasZigbeeSensor(const uint8_t (&sensor)[8]) {
  const uint8_t empty[8]{};
  return memcmp(sensor, empty, sizeof(empty)) != 0;
}

bool beginZigbee(const uint8_t (&sensor)[8], uint8_t wifiChannel) {
  if (state != ZigbeeState::Idle) {
    return state != ZigbeeState::Failed;
  }
  memcpy(selected, sensor, sizeof(selected));
  // Pick a common Aqara channel away from the access point on first formation.
  channelMask = 1UL << (wifiChannel > 0 && wifiChannel <= 6 ? 25 : 11);
  esp_zb_platform_config_t platform{};
  platform.radio_config.radio_mode = ZB_RADIO_MODE_NATIVE;
  platform.host_config.host_connection_mode = ZB_HOST_CONNECTION_MODE_NONE;
  reports = xQueueCreate(1, sizeof(ZigbeeReading));
  state = ZigbeeState::Starting;
  if (reports && esp_coex_wifi_i154_enable() == ESP_OK && esp_zb_platform_config(&platform) == ESP_OK &&
      xTaskCreate(zigbeeTask, "zigbee", 8192, nullptr, 5, nullptr) == pdPASS) {
    return true;
  }
  if (reports) {
    vQueueDelete(reports);
    reports = nullptr;
  }
  state = ZigbeeState::Failed;
  return false;
}

ZigbeeState zigbeeState() {
  return state.load();
}

uint8_t zigbeeChannel() {
  return networkChannel.load();
}

bool zigbeePairingOpen() {
  const uint32_t until = pairingUntil.load();
  return until != 0 && static_cast<int32_t>(until - millis()) > 0;
}

bool zigbeeDeviceAnnounced() {
  return deviceAnnounced.load();
}

void setZigbeeTrace(bool enabled) {
  traceEnabled = enabled;
}

bool openZigbeePairing() {
  if (state != ZigbeeState::Ready || !esp_zb_lock_acquire(pdMS_TO_TICKS(100))) {
    return false;
  }
  const bool opened = esp_zb_bdb_open_network(ZigbeePairingSeconds) == ESP_OK;
  if (opened) {
    clearPairingCandidate();
    pairingUntil = millis() + ZigbeePairingSeconds * 1000UL;
  }
  esp_zb_lock_release();
  return opened;
}

bool closeZigbeePairing() {
  if (!zigbeePairingOpen()) {
    return true;
  }
  if (!esp_zb_lock_acquire(pdMS_TO_TICKS(100))) {
    return false;
  }
  const bool closed = esp_zb_bdb_close_network() == ESP_OK;
  if (closed) {
    pairingUntil = 0;
    clearPairingCandidate();
  }
  esp_zb_lock_release();
  return closed;
}

bool readZigbee(ZigbeeReading& reading) {
  return reports && xQueueReceive(reports, &reading, 0) == pdTRUE;
}

void acceptZigbeeSensor(const uint8_t (&sensor)[8]) {
  if (esp_zb_lock_acquire(portMAX_DELAY)) {
    memcpy(selected, sensor, sizeof(selected));
    latest = candidate;
    candidate = {};
    candidateVerified = false;
    pairingUntil = 0;
    esp_zb_bdb_close_network();
    xQueueOverwrite(reports, &latest);
    esp_zb_lock_release();
  }
}

}  // namespace gh
#endif
