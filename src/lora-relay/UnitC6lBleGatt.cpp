#include "UnitC6lBleGatt.h"

#ifdef GREENHOUSE_UNIT_C6L

#include "BleThermometers.h"
#include "FirmwareUpdate.h"

#include <NimBLEDevice.h>
#include <esp_random.h>
#include <initializer_list>
#include <mbedtls/hkdf.h>
#include <mbedtls/platform_util.h>

extern "C" {
#include <mbedtls/constant_time.h>
}

namespace {

constexpr uint32_t RetryMs = 30000;
constexpr uint32_t AdvertisementLifetimeMs = 4000;
constexpr uint32_t LoginTimeoutMs = 25000;
constexpr uint32_t ReadingIntervalMs = 6000;
constexpr uint32_t ReadingTimeoutMs = 30000;
constexpr size_t AddressBytes = 6;
constexpr char XiaomiDataService[] = "ebe0ccb0-7a0a-4b0c-8a1a-6ff2997da3a6";
constexpr char XiaomiMeasurement[] = "ebe0ccc1-7a0a-4b0c-8a1a-6ff2997da3a6";

enum class Status {
  Disabled, Waiting, Connecting, Authenticating, Reading, Connected, Unavailable,
  LoginServiceMissing, LoginSubscriptionFailed, LoginNonceFailed, LoginProofMissing,
  LoginProofMismatch, LoginResultMissing, LoginDeclined, LoginDisconnected
};
enum class Channel { Control, Transfer, Measurement };

struct Frame {
  uint8_t data[36];
  uint8_t size;
  Channel channel;
};

struct Target {
  uint8_t address[AddressBytes]{};
  uint8_t token[gh::XiaomiDeviceTokenBytes]{};
  uint32_t revision = 0;
  bool enabled = false;
};

struct Advertisement {
  NimBLEAddress peer;
  uint32_t seenAt = 0;
  uint32_t scanGeneration = 0;
};

portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
Target target;
Advertisement candidate;
bool candidateReady = false;
Status status = Status::Disabled;
TaskHandle_t workerTask = nullptr;
QueueHandle_t incoming = nullptr;

bool current(uint32_t revision) {
  portENTER_CRITICAL(&lock);
  const bool active = target.enabled && target.revision == revision;
  portEXIT_CRITICAL(&lock);
  return active && !gh::firmwareOperationBusy();
}

void setStatus(uint32_t revision, Status value) {
  portENTER_CRITICAL(&lock);
  if (target.revision == revision) status = value;
  portEXIT_CRITICAL(&lock);
}

uint16_t read16(const uint8_t* bytes) {
  return uint16_t(bytes[0]) | (uint16_t(bytes[1]) << 8);
}

bool send(NimBLERemoteCharacteristic* channel, const uint8_t* bytes, size_t count) {
  return (channel->canWrite() || channel->canWriteNoResponse()) &&
         channel->writeValue(bytes, count, channel->canWrite());
}

bool send(NimBLERemoteCharacteristic* channel, std::initializer_list<uint8_t> bytes) {
  return send(channel, bytes.begin(), bytes.size());
}

bool hasPrefix(const Frame& frame, std::initializer_list<uint8_t> prefix) {
  return frame.size >= prefix.size() && memcmp(frame.data, prefix.begin(), prefix.size()) == 0;
}

bool equals(const Frame& frame, std::initializer_list<uint8_t> bytes) {
  return frame.size == bytes.size() && hasPrefix(frame, bytes);
}

bool subscribe(NimBLERemoteCharacteristic* attribute, Channel channel) {
  if (!attribute || (!attribute->canNotify() && !attribute->canIndicate())) return false;
  return attribute->subscribe(attribute->canNotify(), [channel](auto*, uint8_t* data, size_t size, bool) {
    Frame frame{};
    if (size > sizeof(frame.data)) return;
    frame.size = size;
    frame.channel = channel;
    memcpy(frame.data, data, size);
    xQueueSend(incoming, &frame, 0);
  });
}

bool loginDeclined(const Frame& frame) {
  if (frame.channel != Channel::Control || frame.size != 4 ||
      frame.data[1] || frame.data[2] || frame.data[3]) return false;
  const auto code = frame.data[0];
  return code == 0x22 || code == 0x23 || (code >= 0xe0 && code <= 0xe3);
}

bool makeLoginProof(const uint8_t* token, const uint8_t* clientNonce, const uint8_t* peerNonce,
                    const uint8_t* peerProof, uint8_t* clientProof) {
  constexpr char Info[] = "mible-login-info";
  uint8_t salt[32], peerSalt[32], material[64], expected[32];
  memcpy(salt, clientNonce, 16);
  memcpy(salt + 16, peerNonce, 16);
  memcpy(peerSalt, peerNonce, 16);
  memcpy(peerSalt + 16, clientNonce, 16);
  const auto* sha = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  const bool valid = sha &&
      mbedtls_hkdf(sha, salt, sizeof(salt), token, gh::XiaomiDeviceTokenBytes,
                   reinterpret_cast<const uint8_t*>(Info), sizeof(Info) - 1, material, sizeof(material)) == 0 &&
      mbedtls_md_hmac(sha, material, 16, peerSalt, sizeof(peerSalt), expected) == 0 &&
      mbedtls_ct_memcmp(peerProof, expected, sizeof(expected)) == 0 &&
      mbedtls_md_hmac(sha, material + 16, 16, salt, sizeof(salt), clientProof) == 0;
  mbedtls_platform_zeroize(material, sizeof(material));
  mbedtls_platform_zeroize(expected, sizeof(expected));
  return valid;
}

// The existing-device Mi Login exchange, including the default-MTU fragments.
Status authenticate(NimBLEClient& client, Target& session) {
  auto* service = client.getService(NimBLEUUID(uint16_t(0xfe95)));
  if (!service) return Status::LoginServiceMissing;
  // Populate the handles before NimBLE searches for each notification descriptor.
  service->getCharacteristics(true);
  auto* control = service->getCharacteristic(NimBLEUUID(uint16_t(0x0010)));
  auto* transfer = service->getCharacteristic(NimBLEUUID(uint16_t(0x0019)));
  if (!control || !transfer) return Status::LoginServiceMissing;
  if (!subscribe(control, Channel::Control) || !subscribe(transfer, Channel::Transfer)) {
    return Status::LoginSubscriptionFailed;
  }

  uint8_t nonceMessage[18]{1, 0}, peerNonce[16], peerProof[32];
  esp_fill_random(nonceMessage + 2, 16);
  Frame frame;
  const uint32_t started = millis();
  Status failure = Status::LoginNonceFailed;
  auto receive = [&](Channel channel, auto matches) {
    while (current(session.revision) && client.isConnected() && millis() - started < LoginTimeoutMs) {
      if (xQueueReceive(incoming, &frame, pdMS_TO_TICKS(100)) != pdTRUE) continue;
      if (loginDeclined(frame)) {
        failure = Status::LoginDeclined;
        return false;
      }
      if (frame.channel == channel && matches(frame)) return true;
    }
    if (!client.isConnected()) failure = Status::LoginDisconnected;
    return false;
  };
  auto transferEquals = [&](std::initializer_list<uint8_t> bytes) {
    return receive(Channel::Transfer, [&](const Frame& incomingFrame) { return equals(incomingFrame, bytes); });
  };
  auto transferPayload = [&](std::initializer_list<uint8_t> prefix, size_t size) {
    return receive(Channel::Transfer, [&](const Frame& incomingFrame) {
      return incomingFrame.size == size && hasPrefix(incomingFrame, prefix);
    });
  };

  if (!send(control, {0x24, 0, 0, 0}) || !send(transfer, {0, 0, 0, 0x0b, 1, 0}) ||
      !transferEquals({0, 0, 1, 1}) || !send(transfer, nonceMessage, sizeof(nonceMessage)) ||
      !receive(Channel::Transfer, [](const Frame& incomingFrame) {
        return equals(incomingFrame, {0, 0, 0, 0x0d, 1, 0}) ||
               (incomingFrame.size == 20 && hasPrefix(incomingFrame, {0, 0, 2, 0x0d}));
      })) return failure;
  const bool fragmented = equals(frame, {0, 0, 0, 0x0d, 1, 0});
  if (fragmented) {
    if (!send(transfer, {0, 0, 1, 1}) || !transferPayload({1, 0}, 18)) return failure;
    memcpy(peerNonce, frame.data + 2, sizeof(peerNonce));
    failure = Status::LoginProofMissing;
    if (!send(transfer, {0, 0, 1, 0}) || !transferEquals({0, 0, 0, 0x0c, 2, 0}) ||
        !send(transfer, {0, 0, 1, 1}) || !receive(Channel::Transfer, [](const Frame& incomingFrame) {
          return incomingFrame.size >= 20 && incomingFrame.size < 34 && hasPrefix(incomingFrame, {1, 0});
        })) return failure;
    const size_t firstSize = frame.size - 2;
    memcpy(peerProof, frame.data + 2, firstSize);
    if (!transferPayload({2, 0}, sizeof(peerProof) - firstSize + 2)) return failure;
    memcpy(peerProof + firstSize, frame.data + 2, sizeof(peerProof) - firstSize);
  } else {
    memcpy(peerNonce, frame.data + 4, sizeof(peerNonce));
    failure = Status::LoginProofMissing;
    if (!send(transfer, {0, 0, 3, 0}) || !transferPayload({0, 0, 2, 0x0c}, 36)) return failure;
    memcpy(peerProof, frame.data + 4, sizeof(peerProof));
  }
  uint8_t proofMessage[34]{1, 0};
  const bool proofOk = makeLoginProof(session.token, nonceMessage + 2, peerNonce, peerProof, proofMessage + 2);
  mbedtls_platform_zeroize(session.token, sizeof(session.token));
  failure = proofOk ? Status::LoginResultMissing : Status::LoginProofMismatch;
  const bool ready = proofOk && current(session.revision) &&
      (fragmented ? send(transfer, {0, 0, 1, 0}) && send(transfer, {0, 0, 0, 0x0a, 2, 0})
                  : send(transfer, {0, 0, 3, 0}) && send(transfer, {0, 0, 0, 0x0a, 1, 0})) &&
      transferEquals({0, 0, 1, 1});
  bool proofSent = false;
  if (ready && fragmented) {
    proofSent = send(transfer, proofMessage, 20);
    proofMessage[18] = 2;
    proofMessage[19] = 0;
    proofSent = proofSent && send(transfer, proofMessage + 18, 16);
  } else if (ready) {
    proofSent = send(transfer, proofMessage, sizeof(proofMessage));
  }
  mbedtls_platform_zeroize(proofMessage, sizeof(proofMessage));
  const bool authenticated = proofSent && receive(Channel::Control, [](const Frame& incomingFrame) {
    return equals(incomingFrame, {0x21, 0, 0, 0});
  });
  return authenticated ? Status::Reading : failure;
}

bool decodeXiaomiMeasurement(const uint8_t* data, size_t size, gh::BleThermometer& sample) {
  if (size != 5) return false;
  const int16_t temperature = static_cast<int16_t>(read16(data));
  const uint16_t voltage = read16(data + 3);
  if (temperature < -3000 || temperature > 10000 || data[2] > 100 || voltage < 1500 || voltage > 4200) return false;
  sample.temperature = temperature;
  sample.humidity = data[2] * 100;
  return true;
}

NimBLERemoteCharacteristic* characteristic(NimBLERemoteService* service, uint16_t uuid) {
  return service ? service->getCharacteristic(NimBLEUUID(uuid)) : nullptr;
}

Status readMeasurements(NimBLEClient& client, const Target& session, const Advertisement& advertisement) {
  auto* environment = client.getService(NimBLEUUID(uint16_t(0x181a)));
  auto* temperature = characteristic(environment, 0x2a6e);
  auto* humidity = characteristic(environment, 0x2a6f);
  auto* battery = characteristic(client.getService(NimBLEUUID(uint16_t(0x180f))), 0x2a19);
  const bool standardReadings = temperature && temperature->canRead() && humidity && humidity->canRead();
  NimBLERemoteCharacteristic* measurements = nullptr;
  if (!standardReadings) {
    auto* service = client.getService(XiaomiDataService);
    measurements = service ? service->getCharacteristic(XiaomiMeasurement) : nullptr;
    if (!measurements) return Status::Unavailable;
    if (!subscribe(measurements, Channel::Measurement) && !measurements->canRead()) return Status::Unavailable;
  }
  uint32_t lastReading = millis();
  uint32_t nextRead = lastReading;
  uint8_t batteryPercent = gh::UnknownBatteryPercent;
  if (battery && battery->canRead()) {
    const auto value = battery->readValue();
    if (value.size() == 1 && value.data()[0] <= 100) batteryPercent = value.data()[0];
  }
  while (client.isConnected() && current(session.revision)) {
    const uint32_t now = millis();
    if (now - lastReading >= ReadingTimeoutMs) return Status::Unavailable;
    gh::BleThermometer sample;
    if (static_cast<int32_t>(now - nextRead) >= 0) {
      nextRead = now + ReadingIntervalMs;
      if (standardReadings) {
        const auto value = temperature->readValue();
        const auto rh = humidity->readValue();
        if (value.size() == 2 && rh.size() == 2) {
          const auto measuredTemperature = static_cast<int16_t>(read16(value.data()));
          const auto measuredHumidity = read16(rh.data());
          if (measuredTemperature >= -3000 && measuredTemperature <= 10000 && measuredHumidity <= 10000) {
            sample.temperature = measuredTemperature;
            sample.humidity = measuredHumidity;
          }
        }
      } else if (measurements && measurements->canRead()) {
        const auto value = measurements->readValue();
        decodeXiaomiMeasurement(value.data(), value.size(), sample);
      }
    }
    if (!gh::validTemperature(sample.temperature)) {
      Frame frame;
      if (xQueueReceive(incoming, &frame, pdMS_TO_TICKS(200)) == pdTRUE && frame.channel == Channel::Measurement) {
        decodeXiaomiMeasurement(frame.data, frame.size, sample);
      }
    }
    if (!gh::validTemperature(sample.temperature) || !current(session.revision)) continue;
    lastReading = millis();
    const int rssi = client.getRssi();
    sample.rssi = gh::validRssi(rssi) ? rssi : gh::UnknownRssi;
    sample.batteryPercent = batteryPercent;
    memcpy(sample.address, session.address, sizeof(sample.address));
    gh::recordC6lBleGattReading(sample, advertisement.scanGeneration);
    setStatus(session.revision, Status::Connected);
  }
  return Status::Waiting;
}

void worker(void*) {
  NimBLEClient* client = nullptr;
  uint32_t previousRevision = 0, retryAt = 0;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(250));
    Target session;
    Advertisement advertisement;
    const uint32_t now = millis();
    portENTER_CRITICAL(&lock);
    if (target.revision != previousRevision) {
      previousRevision = target.revision;
      retryAt = now;
    }
    const bool ready = candidateReady && target.enabled && now - candidate.seenAt < AdvertisementLifetimeMs &&
                       static_cast<int32_t>(now - retryAt) >= 0;
    if (ready) {
      session = target;
      advertisement = candidate;
      candidateReady = false;
    }
    portEXIT_CRITICAL(&lock);
    if (!ready) continue;
    if (!current(session.revision)) {
      mbedtls_platform_zeroize(session.token, sizeof(session.token));
      continue;
    }
    setStatus(session.revision, Status::Connecting);
    if (!client) client = NimBLEDevice::createClient();
    xQueueReset(incoming);
    Status outcome = Status::Unavailable;
    if (client) {
      client->setConnectTimeout(5000);
      NimBLEDevice::getScan()->stop();
      if (client->connect(advertisement.peer)) {
        setStatus(session.revision, Status::Authenticating);
        outcome = authenticate(*client, session);
        if (outcome == Status::Reading) {
          gh::resumeC6lBleScan();
          setStatus(session.revision, outcome);
          outcome = readMeasurements(*client, session, advertisement);
        } else if (current(session.revision)) {
          setStatus(session.revision, outcome);
          Serial.printf("Direct Bluetooth (MTU %u): %s\r\n",
                        static_cast<unsigned>(client->getMTU()), gh::c6lBleGattStatus());
        } else {
          outcome = Status::Waiting;
        }
        client->disconnect();
      }
    }
    mbedtls_platform_zeroize(session.token, sizeof(session.token));
    gh::resumeC6lBleScan();
    setStatus(session.revision, outcome);
    retryAt = millis() + RetryMs;
  }
}

}  // namespace

void gh::configureC6lBleGatt(const uint8_t* address, const uint8_t* deviceToken) {
  if (deviceToken && !workerTask) {
    if (!incoming) incoming = xQueueCreate(12, sizeof(Frame));
    if (incoming) xTaskCreate(worker, "ble-direct", 5120, nullptr, 1, &workerTask);
  }
  portENTER_CRITICAL(&lock);
  memcpy(target.address, address, sizeof(target.address));
  if (deviceToken) memcpy(target.token, deviceToken, sizeof(target.token));
  else mbedtls_platform_zeroize(target.token, sizeof(target.token));
  target.enabled = deviceToken && workerTask;
  status = deviceToken ? (target.enabled ? Status::Waiting : Status::Unavailable) : Status::Disabled;
  ++target.revision;
  candidateReady = false;
  portEXIT_CRITICAL(&lock);
  if (workerTask) xTaskNotifyGive(workerTask);
}

void gh::offerC6lBleGatt(const uint8_t* address, const NimBLEAddress& peer, uint32_t scanGeneration) {
  const uint32_t now = millis();
  portENTER_CRITICAL(&lock);
  const bool use = target.enabled && memcmp(target.address, address, sizeof(target.address)) == 0;
  if (use) {
    candidate = {peer, now, scanGeneration};
    candidateReady = true;
  }
  portEXIT_CRITICAL(&lock);
  if (use) xTaskNotifyGive(workerTask);
}

const char* gh::c6lBleGattStatus() {
  portENTER_CRITICAL(&lock);
  const auto value = status;
  portEXIT_CRITICAL(&lock);
  switch (value) {
    case Status::Waiting: return "Waiting for a connectable Bluetooth signal";
    case Status::Connecting: return "Opening Bluetooth connection";
    case Status::Authenticating: return "Authenticating with Xiaomi token";
    case Status::Reading: return "Authenticated · Waiting for a direct reading";
    case Status::Connected: return "Receiving direct readings";
    case Status::LoginServiceMissing: return "Xiaomi login service unavailable · Using broadcasts";
    case Status::LoginSubscriptionFailed: return "Could not enable Xiaomi login notifications · Using broadcasts";
    case Status::LoginNonceFailed: return "No Xiaomi login challenge · Using broadcasts";
    case Status::LoginProofMissing: return "Incomplete Xiaomi login proof · Using broadcasts";
    case Status::LoginProofMismatch: return "Xiaomi token does not match the sensor proof · Using broadcasts";
    case Status::LoginResultMissing: return "No Xiaomi login confirmation · Using broadcasts";
    case Status::LoginDeclined: return "Thermometer declined Xiaomi login · Using broadcasts";
    case Status::LoginDisconnected: return "Thermometer disconnected during login · Using broadcasts";
    case Status::Unavailable: return "Direct reading unavailable · Listening for broadcasts";
    default: return "Broadcasts";
  }
}

#endif
