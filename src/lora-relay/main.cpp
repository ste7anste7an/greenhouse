#include <Arduino.h>
#include <Preferences.h>

#include "BleThermometers.h"
#include "GreenhouseLora.h"
#include "RelayMaintenance.h"
#if defined(GREENHOUSE_T190_RELAY) || defined(GREENHOUSE_UNIT_C6L)
#include "GatewayLoopWatchdog.h"
#include "Sx1262Radio.h"
#endif
#ifdef GREENHOUSE_UNIT_C6L
#include <esp_system.h>
#include <mbedtls/platform_util.h>
#endif
#ifdef GREENHOUSE_RELAY_MAINTENANCE
#include "HeaterLora.h"
#include "RelayHeaters.h"
#include "SetupWifi.h"
#endif
#ifdef GREENHOUSE_UNIT_C6L
#include "UnitC6lBleGatt.h"
#include "UnitC6lRelayDisplay.h"
#elif defined(GREENHOUSE_TTGO_LORA)
#include "TtgoLoraDisplay.h"
#endif

#ifdef GREENHOUSE_UNIT_C6L
SET_LOOP_TASK_STACK_SIZE(8192)
#elif defined(GREENHOUSE_RELAY_MAINTENANCE)
SET_LOOP_TASK_STACK_SIZE(6144)
#endif

namespace {

#if defined(GREENHOUSE_T190_RELAY) || defined(GREENHOUSE_UNIT_C6L)
gh::GatewayLoopWatchdog loopWatchdog;
#endif

enum class State { CheckRadio, Configure, Idle, SetSender, Send, Turnaround, SetReceiver, Listen };
#if defined(GREENHOUSE_T190_RELAY) || defined(GREENHOUSE_UNIT_C6L)
using RelayRadio = gh::Sx1262Radio;
RelayRadio radio;
#else
using RelayRadio = gh::Rak811;
RelayRadio radio(Serial2);
#endif
Preferences settings;
State state = State::CheckRadio;
bool radioCheckRequested = false;
#ifdef GREENHOUSE_LORA_LOOPBACK_TEST
bool loopbackRequested = false;
#endif
gh::LoraReport report{};
uint8_t sensorAddress[6]{};
bool sensorSelected = false;
constexpr uint8_t AutomaticSensor[6]{};
#ifdef GREENHOUSE_UNIT_C6L
constexpr char BleConfigKey[] = "bleConfig";
constexpr char BleDirectConfigKey[] = "bleDirect";
constexpr uint8_t TokenSaved = 1;
constexpr uint8_t DirectEnabled = 2;
struct SensorBindKey {
  uint8_t address[6]{};
  uint8_t bindKey[16]{};
};
struct SensorDeviceToken {
  uint8_t bytes[gh::XiaomiDeviceTokenBytes]{};
  uint8_t flags = 0;
};
struct SensorConfig {
  uint8_t selected[6]{};
  SensorBindKey keys[gh::RelayBleBindKeyCapacity]{};
  SensorDeviceToken tokens[gh::RelayBleBindKeyCapacity]{};
};
static_assert(sizeof(SensorBindKey) == 22);
constexpr size_t LegacyBleConfigBytes = 6 + 22 * gh::RelayBleBindKeyCapacity;
static_assert(offsetof(SensorConfig, tokens) == LegacyBleConfigBytes);
static_assert(sizeof(SensorConfig) == LegacyBleConfigBytes + 13 * gh::RelayBleBindKeyCapacity);
SensorConfig sensorConfig;
bool sensorSelectionPending;
portMUX_TYPE sensorSelectionLock = portMUX_INITIALIZER_UNLOCKED;
SemaphoreHandle_t sensorSettingsLock;
#endif
uint32_t nextReportAt = 0;
#if defined(GREENHOUSE_TTGO_LORA) || defined(GREENHOUSE_UNIT_C6L)
uint32_t nextProbeAt = 0;
#endif
bool sendingProbe = false;
#ifdef GREENHOUSE_RELAY_MAINTENANCE
bool heaterProbe;
bool heaterLinkOnline;
uint32_t nextHeaterProbeAt;
#if defined(GREENHOUSE_T190_RELAY) || defined(GREENHOUSE_UNIT_C6L)
constexpr uint32_t FastHeaterProbeMs = 3000;
constexpr uint32_t ProbeAfterReportMs = 1000;
constexpr uint8_t FastHeaterMissLimit = 3;
uint8_t fastHeaterMisses;
#endif
#endif
uint32_t probeSequence = 0;
uint32_t completedProbes = 0;
uint32_t probeReplies = 0;
#if defined(GREENHOUSE_TTGO_LORA) || defined(GREENHOUSE_UNIT_C6L)
gh::LoraDisplayLink displayLink = gh::LoraDisplayLink::Waiting;
#endif
uint32_t stateAt = 0;
uint32_t transmitErrors = 0;
uint32_t acknowledgements = 0;
int lastDownlinkRssi = 0;
int lastDownlinkSnr = 0;
char usbLine[48]{};
size_t usbLength = 0;
bool usbOverflow = false;

#ifdef GREENHOUSE_UNIT_C6L
void printC6lHealth() {
  Serial.printf("C6L reset reason %d, uptime %lu s, free heap %u bytes, minimum %u bytes.\r\n",
                static_cast<int>(esp_reset_reason()), static_cast<unsigned long>(millis() / 1000),
                ESP.getFreeHeap(), ESP.getMinFreeHeap());
}
#endif

void printAddress(const uint8_t* address) {
  Serial.printf("%02X:%02X:%02X:%02X:%02X:%02X",
                address[0], address[1], address[2], address[3], address[4], address[5]);
}

void selectSensor(const uint8_t* address, const uint8_t* bindKey = nullptr, const uint8_t* deviceToken = nullptr) {
  memcpy(sensorAddress, address, sizeof(sensorAddress));
  sensorSelected = memcmp(sensorAddress, AutomaticSensor, sizeof(sensorAddress)) != 0;
  gh::followBleThermometer(sensorAddress, bindKey);
#ifdef GREENHOUSE_UNIT_C6L
  gh::configureC6lBleGatt(sensorAddress, deviceToken);
#else
  (void)deviceToken;
#endif
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  gh::resetRelayHeaterTemperature();
#endif
  if (!sensorSelected) {
    Serial.println("Following a single compatible BLE thermometer automatically.");
    return;
  }
  Serial.print("Following BLE thermometer ");
  printAddress(sensorAddress);
  Serial.println();
}

#ifdef GREENHOUSE_UNIT_C6L
int findBindKey(const SensorConfig& config, const uint8_t* address) {
  for (size_t i = 0; i < gh::RelayBleBindKeyCapacity; ++i) {
    if (memcmp(config.keys[i].address, address, sizeof(AutomaticSensor)) == 0) return static_cast<int>(i);
  }
  return -1;
}

void applySensorSelection() {
  SensorBindKey selection;
  SensorDeviceToken direct;
  bool hasBindKey = false;
  portENTER_CRITICAL(&sensorSelectionLock);
  const bool pending = sensorSelectionPending;
  if (pending) {
    memcpy(selection.address, sensorConfig.selected, sizeof(selection.address));
    if (memcmp(selection.address, AutomaticSensor, sizeof(selection.address)) != 0) {
      const int slot = findBindKey(sensorConfig, selection.address);
      if (slot >= 0) {
        memcpy(selection.bindKey, sensorConfig.keys[slot].bindKey, sizeof(selection.bindKey));
        hasBindKey = true;
        direct = sensorConfig.tokens[slot];
      }
    }
    sensorSelectionPending = false;
  }
  portEXIT_CRITICAL(&sensorSelectionLock);
  if (pending) {
    const bool directEnabled = (direct.flags & (TokenSaved | DirectEnabled)) == (TokenSaved | DirectEnabled);
    selectSensor(selection.address, hasBindKey ? selection.bindKey : nullptr, directEnabled ? direct.bytes : nullptr);
  }
  mbedtls_platform_zeroize(selection.bindKey, sizeof(selection.bindKey));
  mbedtls_platform_zeroize(direct.bytes, sizeof(direct.bytes));
}

bool loadSensorConfig() {
  if (settings.isKey(BleDirectConfigKey) && settings.getBytesLength(BleDirectConfigKey) == sizeof(sensorConfig) &&
      settings.getBytes(BleDirectConfigKey, &sensorConfig, sizeof(sensorConfig)) == sizeof(sensorConfig)) {
    return true;
  }
  if (settings.isKey(BleConfigKey) && settings.getBytesLength(BleConfigKey) == LegacyBleConfigBytes &&
      settings.getBytes(BleConfigKey, &sensorConfig, LegacyBleConfigBytes) == LegacyBleConfigBytes) {
    return true;
  }

  // v1.8 stored the address in ble. v1.9 optionally appended its 16-byte key.
  const size_t bytes = settings.getBytesLength("ble");
  SensorBindKey legacy;
  if ((bytes != sizeof(legacy.address) && bytes != sizeof(legacy)) ||
      settings.getBytes("ble", &legacy, bytes) != bytes) return false;
  memcpy(sensorConfig.selected, legacy.address, sizeof(sensorConfig.selected));
  if (bytes == sizeof(legacy) && memcmp(legacy.address, AutomaticSensor, sizeof(legacy.address)) != 0) {
    sensorConfig.keys[0] = legacy;
  }
  mbedtls_platform_zeroize(legacy.bindKey, sizeof(legacy.bindKey));
  return true;
}
#endif

void usbCommand(const char* line) {
#ifdef GREENHOUSE_UNIT_C6L
  if (strcmp(line, "STATUS") == 0) {
    printC6lHealth();
    return;
  }
#endif
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  if (strcmp(line, "SETUP PASSWORD") == 0) {
    gh::printGatewaySetupPassword();
    return;
  }
  if (strcmp(line, "OTA PASSWORD") == 0) {
    gh::requestRelayOtaPassword();
    return;
  }
#endif
#ifdef GREENHOUSE_LORA_LOOPBACK_TEST
  if (strcasecmp(line, "LORA LOOPBACK") == 0) {
    loopbackRequested = true;
    return;
  }
#endif
  if (strcasecmp(line, "LORA AT") == 0 || strcasecmp(line, "LORA CHECK") == 0) {
    radioCheckRequested = true;
    return;
  }
  if (strcasecmp(line, "BLE LIST") == 0) {
    gh::BleThermometer devices[gh::BleDiscoveryCapacity];
    gh::nearbyBleThermometers(devices);
    Serial.println("Discovered thermometers:");
    for (const auto& device : devices) {
      if (!device.detected) continue;
      printAddress(device.address);
      Serial.printf("  %d dBm%s\r\n", device.rssi, device.encrypted ? "  encrypted" : "");
    }
    return;
  }
  uint8_t address[6]{};
  int consumed = 0;
  if (sscanf(line, "BLE SELECT %2hhx:%2hhx:%2hhx:%2hhx:%2hhx:%2hhx%n",
             &address[0], &address[1], &address[2], &address[3], &address[4], &address[5], &consumed) == 6 &&
      consumed && !line[consumed]) {
#ifdef GREENHOUSE_UNIT_C6L
    if (gh::saveRelayBleSelection(address) != gh::RelayBleSaveResult::Saved) {
      Serial.println("Could not save BLE address");
    }
#else
    if (settings.putBytes("ble", address, sizeof(address)) == sizeof(address)) {
      selectSensor(address);
    } else {
      Serial.println("Could not save BLE address");
    }
#endif
    return;
  }
  Serial.println("Commands: BLE LIST, BLE SELECT AA:BB:CC:DD:EE:FF, LORA CHECK");
#ifdef GREENHOUSE_UNIT_C6L
  Serial.println("STATUS: show reset reason, uptime, and heap.");
  Serial.println("Tap the user button to cycle through the overview, Wi-Fi IP, LoRa and BLE screens.");
  Serial.println("Hold the user button for five seconds to toggle maintenance Wi-Fi.");
#elif defined(GREENHOUSE_T190_RELAY)
  Serial.println("Tap the Wi-Fi button for diagnostics; hold five seconds to toggle maintenance.");
#endif
#ifdef GREENHOUSE_LORA_LOOPBACK_TEST
  Serial.println("Test command: LORA LOOPBACK");
#endif
}

void serviceUsb() {
  while (Serial.available()) {
    const char ch = Serial.read();
    if (ch == '\r' || ch == '\n') {
      if (usbLength && !usbOverflow) {
        usbLine[usbLength] = 0;
        usbCommand(usbLine);
      }
      usbLength = 0;
      usbOverflow = false;
    } else if (usbLength < sizeof(usbLine) - 1) {
      usbLine[usbLength++] = ch;
    } else {
      usbOverflow = true;
    }
  }
}

void autoSelect(uint32_t now) {
  static uint32_t lastSearchAt = 14000;
  if (sensorSelected || now < 15000 || now - lastSearchAt < 1000) return;
  lastSearchAt = now;
  gh::BleThermometer devices[gh::BleDiscoveryCapacity];
  gh::nearbyBleThermometers(devices);
  const gh::BleThermometer* candidate = nullptr;
  for (const auto& device : devices) {
    if (!device.detected || device.encrypted || !gh::validTemperature(device.temperature) ||
        now - device.temperatureAt >= gh::LoraBleTimeoutMs) continue;
    if (candidate) return;
    candidate = &device;
  }
  if (candidate) selectSensor(candidate->address);
}

void readSensor(gh::LoraReport& sample, uint32_t* temperatureAt = nullptr) {
  sample.temperature = gh::InvalidTemperature;
  sample.humidity = gh::InvalidHumidity;
  sample.battery = gh::UnknownBatteryPercent;
  sample.bleRssi = gh::UnknownRssi;
  sample.bleAgeSeconds = UINT16_MAX;

  gh::BleThermometer sensor;
  if (!sensorSelected || !gh::readBleThermometer(sensorAddress, sensor)) return;
  const uint32_t now = millis();
  if (now - sensor.seenAt < gh::LoraBleTimeoutMs) {
    sample.battery = sensor.batteryPercent;
    if (gh::validRssi(sensor.rssi)) sample.bleRssi = sensor.rssi;
  }
  if (gh::validTemperature(sensor.temperature)) {
    const uint32_t age = now - sensor.temperatureAt;
    sample.bleAgeSeconds = min(age / 1000, static_cast<uint32_t>(UINT16_MAX - 1));
    if (age < gh::LoraBleTimeoutMs) {
      sample.temperature = sensor.temperature;
      if (temperatureAt) *temperatureAt = sensor.temperatureAt;
    }
  }
  if (now - sensor.humidityAt < gh::LoraBleTimeoutMs) sample.humidity = sensor.humidity;
}

void prepareReport(uint32_t now) {
  ++report.sequence;
  report.uptimeSeconds = now / 1000;
  report.freeHeap = ESP.getFreeHeap();
  report.transmitErrors = transmitErrors;
  report.acknowledgements = acknowledgements;
  report.downlinkRssi = lastDownlinkRssi;
  report.downlinkSnr = lastDownlinkSnr;
  readSensor(report);
}

#if defined(GREENHOUSE_TTGO_LORA) || defined(GREENHOUSE_UNIT_C6L)
uint32_t probeInterval() {
#if defined(GREENHOUSE_T190_RELAY) || defined(GREENHOUSE_UNIT_C6L)
  if (heaterLinkOnline) return FastHeaterProbeMs;
#endif
  return gh::LoraProbeIntervalMs;
}
#endif

void startExchange(uint32_t now) {
  if (static_cast<int32_t>(now - nextReportAt) >= 0) {
    nextReportAt = now + gh::LoraReportIntervalMs;
#if defined(GREENHOUSE_TTGO_LORA) || defined(GREENHOUSE_UNIT_C6L)
    nextProbeAt = now + probeInterval();
#if defined(GREENHOUSE_T190_RELAY) || defined(GREENHOUSE_UNIT_C6L)
    if (heaterLinkOnline) nextProbeAt = now + ProbeAfterReportMs;
#endif
#endif
    sendingProbe = false;
    prepareReport(now);
#if defined(GREENHOUSE_TTGO_LORA) || defined(GREENHOUSE_UNIT_C6L)
  } else if (nextProbeAt && static_cast<int32_t>(now - nextProbeAt) >= 0) {
    nextProbeAt = now + probeInterval();
    // Leave room for the telemetry exchange if timing slipped.
    if (static_cast<int32_t>(nextReportAt - now) < 3000) return;
    sendingProbe = true;
    ++probeSequence;
#endif
  } else {
    return;
  }
  radio.sendMode();
  state = State::SetSender;
}

void sendPacket() {
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  heaterProbe = false;
#endif
  if (sendingProbe) {
#ifdef GREENHOUSE_RELAY_MAINTENANCE
    const uint32_t now = millis();
    gh::HeaterPacket status{};
    if ((heaterLinkOnline || !nextHeaterProbeAt || static_cast<int32_t>(now - nextHeaterProbeAt) >= 0) &&
        gh::makeRelayHeaterProbe(status, probeSequence)) {
      heaterProbe = true;
      nextHeaterProbeAt = now + 30000;
      radio.send(&status, sizeof(status));
      return;
    }
#endif
    const gh::LoraAck probe{gh::LoraProbeTag, report.node, report.session, probeSequence};
    radio.send(&probe, sizeof(probe));
  } else {
    radio.send(&report, sizeof(report));
  }
}

void countProbe() {
  if (sendingProbe) ++completedProbes;
}

#if defined(GREENHOUSE_TTGO_LORA) || defined(GREENHOUSE_UNIT_C6L)
void serviceDisplay() {
  static uint32_t displayedAt;
  const uint32_t now = millis();
  if (now - displayedAt < 200) return;
  displayedAt = now;
  gh::LoraReport sample{};
  uint8_t heaterOnMask = 0;
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  uint32_t temperatureAt = 0;
  readSensor(sample, &temperatureAt);
  gh::observeRelayHeaterTemperature(sample.temperature, temperatureAt, sample.humidity, sample.bleRssi);
  heaterOnMask = gh::relayHeaterOnMask();
#else
  readSensor(sample);
#endif
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  gh::updateRelayMaintenance({report.sequence, acknowledgements, completedProbes, probeReplies,
                              transmitErrors, sample.temperature, sample.humidity,
                              static_cast<int16_t>(lastDownlinkRssi), static_cast<int8_t>(lastDownlinkSnr),
                              displayLink == gh::LoraDisplayLink::Connected});
#endif
#ifdef GREENHOUSE_UNIT_C6L
  gh::showUnitC6lRelay(sample, displayLink, heaterOnMask, report.node, acknowledgements || probeReplies,
                       lastDownlinkRssi, lastDownlinkSnr);
#else
  gh::showTtgoLoraRelay(sample.temperature, sample.humidity, lastDownlinkRssi, lastDownlinkSnr,
                        completedProbes, probeReplies, displayLink, heaterOnMask);
#endif
}
#endif

void noteLinkFailure() {
#if defined(GREENHOUSE_TTGO_LORA) || defined(GREENHOUSE_UNIT_C6L)
  displayLink = gh::LoraDisplayLink::Failed;
#endif
}

void retryRadio() {
  radio.configure();
  state = State::Configure;
#ifdef GREENHOUSE_UNIT_C6L
  stateAt = millis();
#endif
}

void checkRadio() {
  radioCheckRequested = false;
  stateAt = millis();
#if defined(GREENHOUSE_T190_RELAY) || defined(GREENHOUSE_UNIT_C6L)
  retryRadio();
#else
  Serial.println("WisNode UART > at+version");
  radio.queryVersion();
  state = State::CheckRadio;
#endif
}

#ifdef GREENHOUSE_LORA_LOOPBACK_TEST
void runLoopback() {
  constexpr char Pattern[] = "GH-UART-32-33-5aA0\r\n";
  constexpr size_t Length = sizeof(Pattern) - 1;
  char received[Length];
  size_t count = 0;
  loopbackRequested = false;
  Serial2.write(reinterpret_cast<const uint8_t*>(Pattern), Length);
  const uint32_t started = millis();
  while (count < Length && millis() - started < 300) {
    if (Serial2.available()) {
      received[count++] = Serial2.read();
    } else {
      delay(1);
    }
  }
  if (count == Length && memcmp(received, Pattern, Length) == 0) {
    Serial.printf("UART LOOPBACK PASS: %u/%u bytes matched at 115200 baud\r\n",
                  static_cast<unsigned>(count), static_cast<unsigned>(Length));
  } else {
    Serial.printf("UART LOOPBACK FAIL: received %u/%u bytes, exact echo required\r\n",
                  static_cast<unsigned>(count), static_cast<unsigned>(Length));
  }
}
#endif

void serviceRadio() {
  radio.poll();
  const uint32_t now = millis();
  const auto result = radio.result();
  const bool radioIdle = state == State::Idle ||
      ((state == State::CheckRadio || state == State::Configure) && result != RelayRadio::Result::Pending);
#ifdef GREENHOUSE_LORA_LOOPBACK_TEST
  if (loopbackRequested && radioIdle) {
    runLoopback();
    return;
  }
#endif
  if (radioCheckRequested && radioIdle) {
    checkRadio();
    return;
  }
  switch (state) {
    case State::CheckRadio:
      if (result == RelayRadio::Result::Ok) {
        retryRadio();
      } else if (result == RelayRadio::Result::Failed) {
        noteLinkFailure();
        Serial.println("WisNode did not answer at+version");
        state = State::Configure;
        stateAt = now;
      }
      break;
    case State::Configure:
      if (result == RelayRadio::Result::Ok) {
        state = State::Idle;
      } else if (result == RelayRadio::Result::Failed && now - stateAt >= 2000) {
        noteLinkFailure();
        stateAt = now;
        retryRadio();
      }
      break;
    case State::Idle:
      startExchange(now);
      break;
    case State::SetSender:
    case State::Send:
      if (result == RelayRadio::Result::Failed) {
        countProbe();
        if (!sendingProbe) ++transmitErrors;
        noteLinkFailure();
        stateAt = now;
        retryRadio();
      } else if (result == RelayRadio::Result::Ok && state == State::SetSender) {
        sendPacket();
        state = State::Send;
      } else if (result == RelayRadio::Result::Ok) {
        Serial.printf("LoRa %s %lu sent\r\n", sendingProbe ? "probe" : "report",
                      static_cast<unsigned long>(sendingProbe ? probeSequence : report.sequence));
        stateAt = now;
        state = State::Turnaround;
      }
      break;
    case State::Turnaround:
      if (now - stateAt >= 150) {
        radio.receiveMode();
        state = State::SetReceiver;
      }
      break;
    case State::SetReceiver:
      if (result == RelayRadio::Result::Ok) {
        state = State::Listen;
      } else if (result == RelayRadio::Result::Failed) {
        countProbe();
        noteLinkFailure();
        stateAt = now;
        retryRadio();
      }
      break;
    case State::Listen: {
#ifdef GREENHOUSE_UNIT_C6L
      if (result == RelayRadio::Result::Failed) {
        countProbe();
        noteLinkFailure();
        retryRadio();
        break;
      }
#endif
      uint8_t bytes[RelayRadio::MaxPayload];
      int rssi, snr;
      const size_t size = radio.take(bytes, sizeof(bytes), rssi, snr);
      const uint32_t sequence = sendingProbe ? probeSequence : report.sequence;
      const uint32_t tag = sendingProbe ? gh::LoraProbeAckTag : gh::LoraAckTag;
      bool acknowledged = false;
#ifdef GREENHOUSE_RELAY_MAINTENANCE
      if (heaterProbe) {
        gh::HeaterPacket reply{};
        if (size == sizeof(reply)) {
          memcpy(&reply, bytes, sizeof(reply));
          acknowledged = gh::receiveRelayHeaterReply(reply, sequence);
          if (acknowledged) {
#if defined(GREENHOUSE_T190_RELAY) || defined(GREENHOUSE_UNIT_C6L)
            if (!heaterLinkOnline) nextProbeAt = now + FastHeaterProbeMs;
            fastHeaterMisses = 0;
#endif
            heaterLinkOnline = true;
          }
        }
      } else
#endif
      if (size == sizeof(gh::LoraAck)) {
        gh::LoraAck ack;
        memcpy(&ack, bytes, sizeof(ack));
        acknowledged = ack.tag == tag && ack.node == report.node && ack.session == report.session &&
                       ack.sequence == sequence;
      }
      if (acknowledged) {
        countProbe();
        if (sendingProbe) ++probeReplies;
        else ++acknowledgements;
#if defined(GREENHOUSE_TTGO_LORA) || defined(GREENHOUSE_UNIT_C6L)
        displayLink = gh::LoraDisplayLink::Connected;
#endif
        lastDownlinkRssi = rssi;
        lastDownlinkSnr = snr;
        Serial.printf("LoRa acknowledgement %lu: %d dBm, SNR %d dB\r\n",
                      static_cast<unsigned long>(sequence), rssi, snr);
        state = State::Idle;
      } else if (now - stateAt >= 2200) {
#ifdef GREENHOUSE_RELAY_MAINTENANCE
        if (heaterProbe) {
          gh::relayHeaterProbeFailed();
          if (!heaterLinkOnline) {
            state = State::Idle;
            break;
          }
#if defined(GREENHOUSE_T190_RELAY) || defined(GREENHOUSE_UNIT_C6L)
          if (++fastHeaterMisses >= FastHeaterMissLimit) {
            heaterLinkOnline = false;
            nextHeaterProbeAt = now;
            nextProbeAt = now + gh::LoraProbeIntervalMs;
          }
          countProbe();
          Serial.println("No LoRa heater acknowledgement");
          noteLinkFailure();
          // A missed reply leaves the SX1262 healthy in receive mode.
          state = State::Idle;
          break;
#else
          heaterLinkOnline = false;
          nextHeaterProbeAt = now;
#endif
        }
#endif
        countProbe();
        Serial.println("No LoRa acknowledgement");
        noteLinkFailure();
#ifdef GREENHOUSE_UNIT_C6L
        // The radio completed TX and entered RX. An absent peer does not
        // require resetting the chip and running its calibration again.
        radio.sendMode();
        if (radio.result() == RelayRadio::Result::Ok) {
          state = State::Idle;
          break;
        }
#endif
        stateAt = now;
        retryRadio();
      }
      break;
    }
  }
}

}  // namespace

#ifdef GREENHOUSE_UNIT_C6L
void gh::relayBleSelection(uint8_t (&address)[6]) {
  portENTER_CRITICAL(&sensorSelectionLock);
  memcpy(address, sensorConfig.selected, sizeof(address));
  portEXIT_CRITICAL(&sensorSelectionLock);
}

bool gh::relayBleHasBindKey(const uint8_t* address) {
  if (memcmp(address, AutomaticSensor, sizeof(AutomaticSensor)) == 0) return false;
  portENTER_CRITICAL(&sensorSelectionLock);
  const bool found = findBindKey(sensorConfig, address) >= 0;
  portEXIT_CRITICAL(&sensorSelectionLock);
  return found;
}

bool gh::relayBleHasDeviceToken(const uint8_t* address) {
  if (memcmp(address, AutomaticSensor, sizeof(AutomaticSensor)) == 0) return false;
  portENTER_CRITICAL(&sensorSelectionLock);
  const int slot = findBindKey(sensorConfig, address);
  const bool found = slot >= 0 && (sensorConfig.tokens[slot].flags & TokenSaved);
  portEXIT_CRITICAL(&sensorSelectionLock);
  return found;
}

void gh::relayBleSavedAddresses(uint8_t (&addresses)[RelayBleBindKeyCapacity][6]) {
  portENTER_CRITICAL(&sensorSelectionLock);
  for (size_t i = 0; i < RelayBleBindKeyCapacity; ++i) {
    memcpy(addresses[i], sensorConfig.keys[i].address, sizeof(addresses[i]));
  }
  portEXIT_CRITICAL(&sensorSelectionLock);
}

gh::RelayBleSaveResult gh::saveRelayBleSelection(const uint8_t (&address)[6], const uint8_t* bindKey,
                                               const uint8_t* deviceToken, RelayBleGattMode mode) {
  const bool manual = memcmp(address, AutomaticSensor, sizeof(address)) != 0;
  if (!manual && (bindKey || deviceToken || mode == RelayBleGattMode::Direct)) return RelayBleSaveResult::Failed;
  if (!sensorSettingsLock || xSemaphoreTake(sensorSettingsLock, 0) != pdTRUE) return RelayBleSaveResult::Failed;
  int slot = manual ? findBindKey(sensorConfig, address) : -1;
  if (bindKey && slot < 0) {
    slot = findBindKey(sensorConfig, AutomaticSensor);
    if (slot < 0) {
      xSemaphoreGive(sensorSettingsLock);
      return RelayBleSaveResult::KeyStoreFull;
    }
  }
  if ((deviceToken && slot < 0) ||
      (mode == RelayBleGattMode::Direct && !deviceToken &&
       (slot < 0 || !(sensorConfig.tokens[slot].flags & TokenSaved)))) {
    xSemaphoreGive(sensorSettingsLock);
    return RelayBleSaveResult::TokenRequired;
  }
  SensorConfig next = sensorConfig;
  memcpy(next.selected, address, sizeof(next.selected));
  if (bindKey) {
    memcpy(next.keys[slot].address, address, sizeof(next.keys[slot].address));
    memcpy(next.keys[slot].bindKey, bindKey, sizeof(next.keys[slot].bindKey));
  }
  if (slot >= 0) {
    auto& direct = next.tokens[slot];
    if (deviceToken) {
      memcpy(direct.bytes, deviceToken, sizeof(direct.bytes));
      direct.flags |= TokenSaved | DirectEnabled;
    }
    if (mode == RelayBleGattMode::Direct) direct.flags |= DirectEnabled;
    else if (mode == RelayBleGattMode::Broadcast) direct.flags &= ~DirectEnabled;
  }
  const bool changed = memcmp(&next, &sensorConfig, sizeof(next)) != 0;
  const bool saved = !changed || settings.putBytes(BleDirectConfigKey, &next, sizeof(next)) == sizeof(next);
  if (changed && saved) {
    // Apply the persisted choice in the main loop, which owns heater and sampling state.
    portENTER_CRITICAL(&sensorSelectionLock);
    sensorConfig = next;
    sensorSelectionPending = true;
    portEXIT_CRITICAL(&sensorSelectionLock);
  }
  mbedtls_platform_zeroize(next.keys, sizeof(next.keys));
  mbedtls_platform_zeroize(next.tokens, sizeof(next.tokens));
  xSemaphoreGive(sensorSettingsLock);
  return saved ? RelayBleSaveResult::Saved : RelayBleSaveResult::Failed;
}
#endif

void setup() {
  Serial.begin(115200);
#if defined(GREENHOUSE_RELAY_MAINTENANCE) && !defined(GREENHOUSE_UNIT_C6L)
  gh::reserveRelayTlsMemory();
#endif
#ifdef GREENHOUSE_UNIT_C6L
  printC6lHealth();
  gh::beginUnitC6lRelayDisplay();
#elif defined(GREENHOUSE_TTGO_LORA)
  gh::beginTtgoLoraDisplay();
#endif
  settings.begin("lora-relay", false);
#ifdef GREENHOUSE_UNIT_C6L
  sensorSettingsLock = xSemaphoreCreateMutex();
  sensorSelectionPending = loadSensorConfig();
  applySensorSelection();
#else
  uint8_t savedAddress[6];
  if (settings.getBytesLength("ble") == sizeof(savedAddress) &&
      settings.getBytes("ble", savedAddress, sizeof(savedAddress)) == sizeof(savedAddress)) {
    selectSensor(savedAddress);
  }
#endif
  gh::startBleScan();
  report.tag = gh::LoraReportTag;
  const uint64_t mac = ESP.getEfuseMac();
  report.node = (static_cast<uint32_t>(mac >> 16) ^ static_cast<uint32_t>(mac)) | 1;
  do {
    report.session = esp_random();
  } while (!report.session);
  radio.begin();
  checkRadio();
  nextReportAt = 15000;
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  gh::beginRelayHeaters();
  gh::beginRelayMaintenance();
#endif
  Serial.printf("Greenhouse LoRa relay %08lX. Type BLE LIST to see thermometers.\r\n",
                static_cast<unsigned long>(report.node));
#if defined(GREENHOUSE_T190_RELAY) || defined(GREENHOUSE_UNIT_C6L)
  loopWatchdog.begin(20000);
#endif
}

void loop() {
#if defined(GREENHOUSE_T190_RELAY) || defined(GREENHOUSE_UNIT_C6L)
  loopWatchdog.heartbeat();
#endif
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  gh::serviceRelayMaintenance();
#endif
  serviceUsb();
#ifdef GREENHOUSE_UNIT_C6L
  applySensorSelection();
#endif
  autoSelect(millis());
  serviceRadio();
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  gh::serviceRelayHeaters();
#endif
#if defined(GREENHOUSE_TTGO_LORA) || defined(GREENHOUSE_UNIT_C6L)
  serviceDisplay();
#endif
  delay(2);
}
