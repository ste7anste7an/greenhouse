#ifdef GREENHOUSE_RELAY_MAINTENANCE

#include "RelayHeaters.h"
#include "FirmwareUpdate.h"
#include "BleThermometers.h"
#include "GreenhouseHeaters.h"
#include "HeaterLora.h"
#include "KakuTransmitter.h"
#if defined(GREENHOUSE_UNIT_C6L)
#include "UnitC6lBoard.h"
#elif defined(GREENHOUSE_T190_RELAY)
#include "T190Board.h"
#endif

#include <Preferences.h>
#include <WebServer.h>

namespace {

using namespace gh;

constexpr char SettingsKey[] = "config-v2";
constexpr char PreviousSettingsKey[] = "config-v1";
constexpr char OutputStateKey[] = "last-output";
constexpr char LinkSessionKey[] = "lora-session";
constexpr unsigned QueueCapacity = 8;
constexpr unsigned EventCapacity = 32;

struct HeaterRequest {
  kaku::Frame frame;
  uint32_t revision;
  uint32_t id;
  uint8_t action;
  HeaterSource source;
};

struct RelayHeaterEvent {
  uint32_t id;
  uint32_t timestamp;
  HeaterWireEvent data;
};

enum class RequestResult { Queued, Empty, Unavailable, Busy };
enum class SaveResult { Saved, Conflict, Failed };

kaku::Transmitter transmitter;
bool transmitterReady;
HeaterRequest requests[QueueCapacity];
unsigned queueStart;
unsigned queueCount;
uint32_t nextJob;
HeaterJob jobs[HeaterJobCapacity];
portMUX_TYPE jobLock = portMUX_INITIALIZER_UNLOCKED;
HeaterRequest active{};
uint8_t burstsStarted;
bool burstInFlight;
uint32_t lastBurstFinishedAt;
Preferences storage;
Preferences outputStorage;
bool storageReady;
bool outputStorageReady;
SemaphoreHandle_t configWriteLock;
uint8_t heaterOnMask;
uint8_t knownHeaters;
HeaterConfig config;
uint32_t revision;
portMUX_TYPE configLock = portMUX_INITIALIZER_UNLOCKED;
uint32_t heaterLinkSession;
uint32_t remoteTransaction;
uint32_t remoteJob;
HeaterProgress remoteResult = HeaterProgress::None;
bool peerHeaterEvents;
bool eventProbeDue;
uint32_t offeredEvent;
RelayHeaterEvent events[EventCapacity];
unsigned eventStart;
unsigned eventCount;
uint32_t nextEvent;
HeaterWireEvent latestSample{};

uint32_t evaluatedRevision;
uint32_t lastSampleAt;
uint32_t lastEvaluationAt;
bool haveSample;
int8_t lastSide[HeaterTriggerCount];

kaku::Frame heaterFrame(const HeaterCode& code, unsigned index) {
  const bool classic = code.bits == 12;
  const uint32_t state = classic ? 0x800 : 0x10;
  const uint32_t value = index % 2 == 0 ? code.value | state : code.value & ~state;
  return {value, classic ? kaku::Format::Classic : kaku::Format::Modern, 0};
}

HeaterConfig readConfig(uint32_t& currentRevision) {
  portENTER_CRITICAL(&configLock);
  const HeaterConfig result = config;
  currentRevision = revision;
  portEXIT_CRITICAL(&configLock);
  return result;
}

RequestResult queueAction(const HeaterConfig& data, uint32_t currentRevision, uint8_t action, HeaterSource source, uint32_t& id) {
  const auto& code = data.codes[action - 1];
  if (!code.bits) return RequestResult::Empty;
  if (!transmitterReady) return RequestResult::Unavailable;
  const auto frame = heaterFrame(code, action - 1);
  portENTER_CRITICAL(&jobLock);
  if (queueCount == QueueCapacity) {
    portEXIT_CRITICAL(&jobLock);
    return RequestResult::Busy;
  }
  if (++nextJob == 0) ++nextJob;
  id = nextJob;
  jobs[id % HeaterJobCapacity] = {id, HeaterProgress::Queued, action, 0, 0};
  requests[(queueStart + queueCount) % QueueCapacity] = {frame, currentRevision, id, action, source};
  ++queueCount;
  portEXIT_CRITICAL(&jobLock);
  return RequestResult::Queued;
}

bool takeRequest(HeaterRequest& request) {
  portENTER_CRITICAL(&jobLock);
  const bool available = queueCount != 0;
  if (available) {
    request = requests[queueStart];
    queueStart = (queueStart + 1) % QueueCapacity;
    --queueCount;
  }
  portEXIT_CRITICAL(&jobLock);
  return available;
}

void updateJob(const HeaterRequest& request, HeaterProgress progress, uint8_t burst) {
  portENTER_CRITICAL(&jobLock);
  auto& job = jobs[request.id % HeaterJobCapacity];
  if (job.id == request.id) job = {request.id, progress, request.action, burst, 0};
  portEXIT_CRITICAL(&jobLock);
}

HeaterJob readJob(uint32_t id) {
  portENTER_CRITICAL(&jobLock);
  const auto job = jobs[id % HeaterJobCapacity];
  portEXIT_CRITICAL(&jobLock);
  return job.id == id ? job : HeaterJob{};
}

void rememberHeaterOutput(uint8_t action) {
  const uint8_t bit = 1U << ((action - 1) / 2);
  const uint8_t next = (action % 2) ? heaterOnMask | bit : heaterOnMask & ~bit;
  if ((knownHeaters & bit) && next == heaterOnMask) return;
  heaterOnMask = next;
  knownHeaters |= bit;
  const uint8_t stored = heaterOnMask | (knownHeaters << 2);
  if (outputStorageReady && outputStorage.putUChar(OutputStateKey, stored) != sizeof(stored)) {
    Serial.println("Could not save the last KaKu heater output state");
  }
}

void forgetOldestEvent() {
  eventStart = (eventStart + 1) % EventCapacity;
  --eventCount;
}

void recordEvent(const HeaterRequest& request) {
  if (eventCount == EventCapacity) {
    forgetOldestEvent();
    Serial.println("Heater event backlog full; discarded oldest event");
  }
  if (++nextEvent == 0) ++nextEvent;
  auto& event = events[(eventStart + eventCount) % EventCapacity];
  event = {nextEvent, millis(), latestSample};
  event.data.action = request.action;
  event.data.source = request.source;
  ++eventCount;
}

bool authorize(WebServer& web, const String& csrf, bool setup) {
  if (!setup) return gh::authorizeGatewayWeb(web, &csrf);
  web.sendHeader("Cache-Control", "no-store");
  web.send(403, "text/plain", "Open the relay dashboard again and retry.");
  return false;
}

SaveResult persistConfig(const HeaterConfig& next, const uint16_t* expectedRevision = nullptr) {
  if (!storageReady || !configWriteLock || xSemaphoreTake(configWriteLock, 0) != pdTRUE) return SaveResult::Failed;
  SaveResult result = SaveResult::Failed;
  if (expectedRevision && *expectedRevision != static_cast<uint16_t>(revision)) {
    result = SaveResult::Conflict;
  } else if (storage.putBytes(SettingsKey, &next, sizeof(next)) == sizeof(next)) {
    portENTER_CRITICAL(&configLock);
    config = next;
    ++revision;
    portEXIT_CRITICAL(&configLock);
    result = SaveResult::Saved;
  }
  xSemaphoreGive(configWriteLock);
  return result;
}

void saveConfig(WebServer& web) {
  HeaterConfig next{};
  uint32_t currentRevision;
  next.intervalMinutes = readConfig(currentRevision).intervalMinutes;
  if (!readHeaterForm(web, next)) return;
  if (persistConfig(next) != SaveResult::Saved) {
    web.send(503, "text/plain", "Could not save heater settings.");
    return;
  }
  web.send(200, "text/plain", "Heater settings saved.");
}

void sendAction(WebServer& web) {
  uint8_t action;
  if (!readHeaterAction(web, action)) return;
  uint32_t currentRevision;
  const auto data = readConfig(currentRevision);
  uint32_t id;
  const auto result = queueAction(data, currentRevision, action, HeaterSource::RelayPage, id);
  switch (result) {
    case RequestResult::Queued:
      sendHeaterJobAccepted(web, id);
      break;
    case RequestResult::Empty:
      web.send(400, "text/plain", "Save a code for this action first.");
      break;
    case RequestResult::Unavailable:
      web.send(503, "text/plain", "KaKu transmitter is unavailable.");
      break;
    case RequestResult::Busy:
      web.send(503, "text/plain", "KaKu transmitter queue is full. Try again shortly.");
      break;
  }
}

}  // namespace

void gh::beginRelayHeaters() {
  storageReady = storage.begin("relay-heaters", false);
  configWriteLock = xSemaphoreCreateMutex();
  HeaterConfig saved{};
  if (storageReady && storage.isKey(SettingsKey) && storage.getBytesLength(SettingsKey) == sizeof(saved) &&
      storage.getBytes(SettingsKey, &saved, sizeof(saved)) == sizeof(saved) && validHeaterConfig(saved)) {
    config = saved;
  } else if (storageReady && !storage.isKey(SettingsKey) && storage.isKey(PreviousSettingsKey)) {
    constexpr size_t PreviousSize = offsetof(HeaterConfig, intervalMinutes);
    if (storage.getBytesLength(PreviousSettingsKey) == PreviousSize &&
        storage.getBytes(PreviousSettingsKey, &saved, PreviousSize) == PreviousSize && validHeaterConfig(saved)) {
      config = saved;
    }
  }
  if (storageReady && heaterLinkConfigured()) {
    const uint32_t previous = storage.isKey(LinkSessionKey) ? storage.getUInt(LinkSessionKey, UINT32_MAX) : 0;
    const uint32_t session = previous + 1;
    if (session && storage.putUInt(LinkSessionKey, session) == sizeof(session)) heaterLinkSession = session;
  }
  outputStorageReady = outputStorage.begin("relay-heaters", false);
  if (outputStorageReady && outputStorage.isKey(OutputStateKey)) {
    const uint8_t savedState = outputStorage.getUChar(OutputStateKey, 0);
    heaterOnMask = savedState & 3;
    knownHeaters = ((savedState >> 2) & 3) | heaterOnMask;
  }
  latestSample.temperature = InvalidTemperature;
  latestSample.humidity = InvalidHumidity;
#if defined(GREENHOUSE_UNIT_C6L)
  constexpr auto HeaterTx = gh::unitC6l::HeaterTx;
#elif defined(GREENHOUSE_T190_RELAY)
  constexpr auto HeaterTx = gh::t190::HeaterTx;
#else
  constexpr auto HeaterTx = GPIO_NUM_27;
#endif
  transmitterReady = transmitter.begin(HeaterTx);
  Serial.printf("KaKu heater transmitter GPIO%d: %s\r\n", static_cast<int>(HeaterTx),
                transmitterReady ? "ready" : "unavailable");
}

void gh::resetRelayHeaterTemperature() {
  haveSample = false;
  for (auto& side : lastSide) side = 0;
}

void gh::observeRelayHeaterTemperature(int16_t temperature, uint32_t sampledAt, uint16_t humidity, int8_t bleRssi) {
  latestSample.temperature = temperature;
  latestSample.humidity = humidity;
  latestSample.bleRssi = bleRssi;
  if (!validTemperature(temperature)) {
    resetRelayHeaterTemperature();
    return;
  }
  uint32_t currentRevision;
  const auto data = readConfig(currentRevision);
  if (currentRevision != evaluatedRevision) {
    resetRelayHeaterTemperature();
    evaluatedRevision = currentRevision;
  }
  const uint32_t now = millis();
  if (haveSample && (lastSampleAt == sampledAt || now - lastEvaluationAt < data.intervalMinutes * 60000UL)) return;
  haveSample = true;
  lastSampleAt = sampledAt;
  lastEvaluationAt = now;
  int8_t selected[HeaterActionCount / 2] = {-1, -1};
  uint8_t actions[HeaterTriggerCount]{};
  int8_t sides[HeaterTriggerCount]{};
  for (unsigned i = 0; i < HeaterTriggerCount; ++i) {
    const auto& trigger = data.triggers[i];
    if (!validTemperature(trigger.temperature) || temperature == trigger.temperature) continue;
    const int8_t side = temperature > trigger.temperature ? 1 : -1;
    sides[i] = side;
    if (lastSide[i] && side != lastSide[i]) {
      const uint8_t action = side > 0 ? trigger.rising : trigger.falling;
      if (action) {
        actions[i] = action;
        auto& winner = selected[(action - 1) / 2];
        if (winner < 0 || side * trigger.temperature >= side * data.triggers[winner].temperature) winner = i;
      }
    }
  }
  for (unsigned i = 0; i < HeaterTriggerCount; ++i) {
    if (!sides[i]) continue;
    uint32_t id;
    if (actions[i] && selected[(actions[i] - 1) / 2] == static_cast<int>(i) &&
        queueAction(data, currentRevision, actions[i], HeaterSource::Temperature, id) != RequestResult::Queued) {
      Serial.printf("Could not queue KaKu heater action for trigger %u\r\n", i + 1);
      continue;
    }
    lastSide[i] = sides[i];
  }
}

void gh::serviceRelayHeaters() {
  if (!transmitterReady || transmitter.busy()) return;
  if (burstInFlight) {
    burstInFlight = false;
    lastBurstFinishedAt = millis();
    rememberHeaterOutput(active.action);
    if (burstsStarted == 1) recordEvent(active);
    if (burstsStarted == HeaterBurstCount) {
      updateJob(active, HeaterProgress::Sent, burstsStarted);
      Serial.printf("KaKu %s sent: %u bursts\r\n", HeaterNames[active.action - 1], HeaterBurstCount);
      active = {};
    } else {
      updateJob(active, HeaterProgress::Pausing, burstsStarted);
    }
  }
  if (!active.id) {
    if (!takeRequest(active)) return;
    burstsStarted = 0;
  }
  portENTER_CRITICAL(&configLock);
  const bool current = active.revision == revision;
  portEXIT_CRITICAL(&configLock);
  if (!current) {
    updateJob(active, HeaterProgress::Cancelled, burstsStarted);
    active = {};
    return;
  }
  if (burstsStarted && millis() - lastBurstFinishedAt < HeaterBurstGapMs) return;
  const auto result = transmitter.send(active.frame, false);
  if (result != ESP_OK) {
    Serial.printf("KaKu %s failed: %s\r\n", HeaterNames[active.action - 1], esp_err_to_name(result));
    updateJob(active, HeaterProgress::Failed, burstsStarted);
    active = {};
    return;
  }
  burstInFlight = true;
  ++burstsStarted;
  updateJob(active, HeaterProgress::Sending, burstsStarted);
  Serial.printf("KaKu %s: burst %u/%u\r\n", HeaterNames[active.action - 1], burstsStarted, HeaterBurstCount);
}

uint8_t gh::relayHeaterOnMask() { return heaterOnMask; }

bool gh::makeRelayHeaterProbe(HeaterPacket& packet, uint32_t slot) {
  if (!heaterLinkSession) return false;
  uint32_t currentRevision;
  const auto data = readConfig(currentRevision);
  packet = {};
  packet.session = heaterLinkSession;
  packet.slot = slot;
  offeredEvent = 0;
  const uint8_t output = heaterOnMask | (knownHeaters << 2);
  if (peerHeaterEvents && eventProbeDue && eventCount) {
    const auto& pending = events[eventStart];
    auto event = pending.data;
    event.ageSeconds = (millis() - pending.timestamp) / 1000;
    packet.kind = HeaterPacketKind::Event;
    packet.id = pending.id;
    packet.detail = output;
    memcpy(&packet.data, &event, sizeof(event));
    offeredEvent = pending.id;
    eventProbeDue = false;
    return sealHeaterPacket(packet);
  }
  eventProbeDue = true;
  packet.id = remoteTransaction;
  packet.revision = static_cast<uint16_t>(currentRevision);
  packet.kind = HeaterPacketKind::Status;
  packet.data = packHeaterConfig(data);
  if (!peerHeaterEvents) packet.data.burst = 0;
  if (remoteJob) {
    const auto job = readJob(remoteJob);
    packet.detail = static_cast<uint8_t>(job.id ? job.progress : HeaterProgress::Unconfirmed);
    packet.data.burst |= job.burst;
  } else {
    packet.detail = static_cast<uint8_t>(remoteResult);
  }
  if (peerHeaterEvents) packet.detail |= output << 4;
  return sealHeaterPacket(packet);
}

bool gh::receiveRelayHeaterReply(HeaterPacket& packet, uint32_t slot) {
  if (!heaterLinkSession || packet.session != heaterLinkSession || packet.slot != slot ||
      (packet.kind != HeaterPacketKind::Reply && packet.kind != HeaterPacketKind::Save &&
       packet.kind != HeaterPacketKind::Switch && packet.kind != HeaterPacketKind::EventAck) ||
      !openHeaterPacket(packet)) return false;
  if (packet.kind == HeaterPacketKind::Reply && packet.id == 0) {
    peerHeaterEvents = packet.data.burst == HeaterEventSupport;
    return true;
  }
  if (offeredEvent) {
    if (packet.kind != HeaterPacketKind::EventAck || packet.id != offeredEvent) return false;
    if (eventCount && events[eventStart].id == offeredEvent) forgetOldestEvent();
    return true;
  }
  if (packet.kind == HeaterPacketKind::EventAck || packet.kind == HeaterPacketKind::Reply) return false;
  if (!packet.id) return false;
  if (packet.id == remoteTransaction) return true;

  remoteTransaction = packet.id;
  remoteJob = 0;
  remoteResult = HeaterProgress::Rejected;
  if (packet.kind == HeaterPacketKind::Save) {
    uint32_t ignoreRevision;
    HeaterConfig next = readConfig(ignoreRevision);
    if (unpackHeaterConfig(packet.data, next)) {
      const uint16_t expectedRevision = packet.revision;
      const auto result = persistConfig(next, &expectedRevision);
      remoteResult = result == SaveResult::Saved ? HeaterProgress::Saved :
                     result == SaveResult::Conflict ? HeaterProgress::Conflict : HeaterProgress::Failed;
    }
  } else if (packet.detail && packet.detail <= HeaterActionCount) {
    uint32_t currentRevision;
    const auto data = readConfig(currentRevision);
    if (packet.revision != static_cast<uint16_t>(currentRevision)) {
      remoteResult = HeaterProgress::Conflict;
    } else {
      const auto result = queueAction(data, currentRevision, packet.detail, HeaterSource::HousePage, remoteJob);
      if (result == RequestResult::Busy || result == RequestResult::Unavailable) remoteResult = HeaterProgress::Failed;
    }
  }
  return true;
}

void gh::relayHeaterProbeFailed() {
  peerHeaterEvents = false;
  eventProbeDue = false;
}

void gh::registerRelayHeaters(WebServer& web, const String& csrf, bool (*viaSetupWifi)()) {
  web.on("/heater/config", HTTP_POST, [&web, &csrf, viaSetupWifi] {
    if (authorize(web, csrf, viaSetupWifi())) saveConfig(web);
  });
  web.on("/heater/send", HTTP_POST, [&web, &csrf, viaSetupWifi] {
    if (authorize(web, csrf, viaSetupWifi())) sendAction(web);
  });
  web.on("/heater/status", HTTP_GET, [&web, viaSetupWifi] {
    if (viaSetupWifi()) {
      web.send(403, "text/plain", "Open the relay dashboard on the LAN.");
      return;
    }
    if (!gh::authorizeGatewayWeb(web)) return;
    HeaterJob copy[HeaterJobCapacity];
    portENTER_CRITICAL(&jobLock);
    memcpy(copy, jobs, sizeof(copy));
    portEXIT_CRITICAL(&jobLock);
    sendHeaterJobs(web, copy, HeaterJobCapacity);
  });
}

void gh::showRelayHeaterSections(HtmlResponse& page, const String& csrf) {
  uint32_t currentRevision;
  showHeaterForms(page, csrf, readConfig(currentRevision));
}

#endif
