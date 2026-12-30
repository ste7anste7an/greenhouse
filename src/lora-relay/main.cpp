#include <Arduino.h>
#include <Preferences.h>

#include "BleThermometers.h"
#include "GreenhouseLora.h"
#include "RelayMaintenance.h"
#if defined(GREENHOUSE_T190_RELAY) || defined(GREENHOUSE_UNIT_C6L)
#include "Sx1262Radio.h"
#endif
#ifdef GREENHOUSE_RELAY_MAINTENANCE
#include "HeaterLora.h"
#include "RelayHeaters.h"
#endif
#ifdef GREENHOUSE_UNIT_C6L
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
uint32_t nextReportAt = 0;
#if defined(GREENHOUSE_TTGO_LORA) || defined(GREENHOUSE_UNIT_C6L)
uint32_t nextProbeAt = 0;
#endif
bool sendingProbe = false;
#ifdef GREENHOUSE_RELAY_MAINTENANCE
bool heaterProbe;
bool heaterLinkOnline;
uint32_t nextHeaterProbeAt;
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

void printAddress(const uint8_t* address) {
  Serial.printf("%02X:%02X:%02X:%02X:%02X:%02X",
                address[0], address[1], address[2], address[3], address[4], address[5]);
}

void selectSensor(const uint8_t* address) {
  memcpy(sensorAddress, address, sizeof(sensorAddress));
  sensorSelected = true;
  gh::followBleThermometer(sensorAddress);
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  gh::resetRelayHeaterTemperature();
#endif
  Serial.print("Following BLE thermometer ");
  printAddress(sensorAddress);
  Serial.println();
}

void usbCommand(const char* line) {
#ifdef GREENHOUSE_RELAY_MAINTENANCE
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
      Serial.printf("  %d dBm%s\n", device.rssi, device.encrypted ? "  encrypted" : "");
    }
    return;
  }
  uint8_t address[6]{};
  int consumed = 0;
  if (sscanf(line, "BLE SELECT %2hhx:%2hhx:%2hhx:%2hhx:%2hhx:%2hhx%n",
             &address[0], &address[1], &address[2], &address[3], &address[4], &address[5], &consumed) == 6 &&
      consumed && !line[consumed]) {
    if (settings.putBytes("ble", address, sizeof(address)) == sizeof(address)) {
      selectSensor(address);
    } else {
      Serial.println("Could not save BLE address");
    }
    return;
  }
  Serial.println("Commands: BLE LIST, BLE SELECT AA:BB:CC:DD:EE:FF, LORA CHECK");
#ifdef GREENHOUSE_UNIT_C6L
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

void startExchange(uint32_t now) {
  if (static_cast<int32_t>(now - nextReportAt) >= 0) {
    nextReportAt = now + gh::LoraReportIntervalMs;
#if defined(GREENHOUSE_TTGO_LORA) || defined(GREENHOUSE_UNIT_C6L)
    nextProbeAt = now + gh::LoraProbeIntervalMs;
#endif
    sendingProbe = false;
    prepareReport(now);
#if defined(GREENHOUSE_TTGO_LORA) || defined(GREENHOUSE_UNIT_C6L)
  } else if (nextProbeAt && static_cast<int32_t>(now - nextProbeAt) >= 0) {
    nextProbeAt = now + gh::LoraProbeIntervalMs;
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
    Serial.printf("UART LOOPBACK PASS: %u/%u bytes matched at 115200 baud\n",
                  static_cast<unsigned>(count), static_cast<unsigned>(Length));
  } else {
    Serial.printf("UART LOOPBACK FAIL: received %u/%u bytes, exact echo required\n",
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
        Serial.printf("LoRa %s %lu sent\n", sendingProbe ? "probe" : "report",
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
          if (acknowledged) heaterLinkOnline = true;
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
        Serial.printf("LoRa acknowledgement %lu: %d dBm, SNR %d dB\n",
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
          heaterLinkOnline = false;
          nextHeaterProbeAt = now;
        }
#endif
        countProbe();
        Serial.println("No LoRa acknowledgement");
        noteLinkFailure();
        stateAt = now;
        retryRadio();
      }
      break;
    }
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
#if defined(GREENHOUSE_RELAY_MAINTENANCE) && !defined(GREENHOUSE_UNIT_C6L)
  gh::reserveRelayTlsMemory();
#endif
#ifdef GREENHOUSE_UNIT_C6L
  gh::beginUnitC6lRelayDisplay();
#elif defined(GREENHOUSE_TTGO_LORA)
  gh::beginTtgoLoraDisplay();
#endif
  settings.begin("lora-relay", false);
  uint8_t savedAddress[6];
  if (settings.getBytesLength("ble") == sizeof(savedAddress) &&
      settings.getBytes("ble", savedAddress, sizeof(savedAddress)) == sizeof(savedAddress)) {
    selectSensor(savedAddress);
  }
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
  Serial.printf("Greenhouse LoRa relay %08lX. Type BLE LIST to see thermometers.\n",
                static_cast<unsigned long>(report.node));
}

void loop() {
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  gh::serviceRelayMaintenance();
#endif
  serviceUsb();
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
