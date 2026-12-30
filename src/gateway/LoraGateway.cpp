#ifdef GREENHOUSE_LORA_GATEWAY

#include "LoraGateway.h"
#include "BleThermometers.h"
#include "GreenhouseWeb.h"
#include "History.h"
#include "RemoteTunnel.h"
#include <esp_timer.h>

namespace gh {
namespace {

void addMetric(String& page, const __FlashStringHelper* label, const String& value) {
  page += F("<dt>");
  page += label;
  page += F("</dt><dd>");
  page += value;
  page += F("</dd>");
}

String withUnit(long value, const char* unit) {
  return String(value) + unit;
}

bool validReport(const LoraReport& report) {
  return report.tag == LoraReportTag && report.node && report.session && report.sequence &&
         (report.temperature == InvalidTemperature ||
          (validTemperature(report.temperature) && report.bleAgeSeconds < LoraBleTimeoutMs / 1000)) &&
         (report.humidity == InvalidHumidity || report.humidity <= 10000) &&
         (report.battery == UnknownBatteryPercent || report.battery <= 100) &&
         (report.bleRssi == UnknownRssi || validRssi(report.bleRssi)) &&
         report.transmitErrors <= report.sequence && report.acknowledgements < report.sequence &&
         (report.downlinkRssi == 0 || (report.downlinkRssi >= -160 && report.downlinkRssi < 0)) &&
         report.downlinkSnr >= -40 && report.downlinkSnr <= 30;
}

}  // namespace

void LoraGateway::begin(History& history, uint32_t gatewaySession) {
  history_ = &history;
  gatewaySession_ = gatewaySession;
  nextHeaterJob_ = esp_random();
  radio_.begin();
  configure();
}

void LoraGateway::configure() {
  radio_.configure();
  state_ = State::Configure;
  stateAt_ = millis();
}

void LoraGateway::receiveMode() {
  radio_.receiveMode();
  state_ = State::SetReceiver;
}

bool LoraGateway::receivePacket() {
  uint8_t bytes[Radio::MaxPayload];
  int rssi, snr;
  const size_t size = radio_.take(bytes, sizeof(bytes), rssi, snr);
  if (size == sizeof(HeaterPacket)) {
    HeaterPacket status;
    memcpy(&status, bytes, sizeof(status));
    receiveHeaterProbe(status, rssi, snr);
    return false;
  }
  LoraReport report{};
  if (size != sizeof(LoraAck) && size != sizeof(report)) return false;
  memcpy(&report, bytes, size);

  LoraAck packet{};
  memcpy(&packet, &report, sizeof(packet));
  const bool probe = size == sizeof(packet) && packet.tag == LoraProbeTag;
  if ((!probe && (size != sizeof(report) || !validReport(report))) ||
      !packet.node || !packet.session || !packet.sequence ||
      (heard() && lastPacket_.node != packet.node)) return false;

  if (lastPacket_.session != packet.session) {
    last_ = {};
    received_ = repliesSent_ = replyErrors_ = lastProbeSequence_ = probesReceived_ = 0;
    heaterSession_ = 0;
    heaterOutputs_ = 0;
    heaterIntervalSupported_ = false;
    if (heaterJobId_) finishHeaterJob(HeaterProgress::Unconfirmed);
  }
  if (packet.sequence <= (probe ? lastProbeSequence_ : last_.sequence)) return false;

  lastPacket_ = packet;
  lastPacketAt_ = millis();
  uplinkRssi_ = rssi;
  uplinkSnr_ = snr;
  state_ = State::WaitToReply;
  heaterReply_ = false;
  if (probe) {
    lastProbeSequence_ = packet.sequence;
    ++probesReceived_;
  } else {
    last_ = report;
    lastReportAt_ = lastPacketAt_;
    ++received_;
  }
  Serial.printf("LoRa %s %lu: RSSI %d dBm, SNR %d dB\r\n", probe ? "probe" : "report",
                static_cast<unsigned long>(packet.sequence), rssi, snr);
  return !probe;
}

bool LoraGateway::receiveHeaterProbe(HeaterPacket& packet, int rssi, int snr) {
  if (!heard() || (packet.kind != HeaterPacketKind::Status && packet.kind != HeaterPacketKind::Event) || !packet.session ||
      packet.slot <= lastProbeSequence_ || !openHeaterPacket(packet)) return false;
  const uint32_t receivedAt = millis();
  eventReply_ = packet.kind == HeaterPacketKind::Event;
  eventToAck_ = 0;
  if (eventReply_) {
    if (packet.session != heaterSession_ || !packet.id || packet.detail > 15) return false;
    heaterOutputs_ = packet.detail;
    if (logHeaterEvent(packet, rssi)) eventToAck_ = packet.id;
  } else if (!acceptHeaterStatus(packet)) {
    return false;
  }
  lastPacket_.tag = LoraProbeTag;
  lastPacket_.sequence = packet.slot;
  lastProbeSequence_ = packet.slot;
  lastPacketAt_ = receivedAt;
  uplinkRssi_ = rssi;
  uplinkSnr_ = snr;
  ++probesReceived_;
  state_ = State::WaitToReply;
  heaterReply_ = true;
  return true;
}

bool LoraGateway::logHeaterEvent(const HeaterPacket& packet, int rssi) {
  HeaterWireEvent event;
  memcpy(&event, &packet.data, sizeof(event));
  if (event.action == 0 || event.action > HeaterActionCount || event.source > HeaterSource::HousePage ||
      event.ageSeconds > UINT32_MAX / 1000 ||
      (event.temperature != InvalidTemperature && !validTemperature(event.temperature))) return false;
  if (loggedEventSession_ == packet.session && loggedEventId_ == packet.id) return true;
  const uint16_t sequence = static_cast<uint16_t>(packet.id);
  if (loggedEventSession_ != packet.session) {
    bool duplicate = false;
    if (!history_->visit([&](const Reading& item) {
          duplicate = item.isHeaterEvent() && item.nodeSession == packet.session && item.sequence == sequence;
          return !duplicate;
        })) return false;
    if (duplicate) {
      loggedEventSession_ = packet.session;
      loggedEventId_ = packet.id;
      return true;
    }
  }
  const uint32_t now = unixTime();
  const uint8_t humidity = event.humidity <= 10000 ? (event.humidity + 50) / 100 + 1 : 0;
  const unsigned ble = validRssi(event.bleRssi) ? -event.bleRssi : 0;
  const uint16_t signals = (static_cast<unsigned>(-rssi) << 8) | ble;
  const uint8_t flags = Reading::HeaterEventTag | (static_cast<unsigned>(event.source) << 2) | (event.action - 1);
  const Reading reading{packet.session, gatewaySession_, now > event.ageSeconds ? now - event.ageSeconds : 0,
      static_cast<int32_t>(esp_timer_get_time() / 1000000) - static_cast<int32_t>(event.ageSeconds),
      sequence, event.temperature, signals, flags, humidity};
  if (!history_->append(reading)) return false;
  loggedEventSession_ = packet.session;
  loggedEventId_ = packet.id;
  return true;
}

bool LoraGateway::acceptHeaterStatus(const HeaterPacket& packet) {
  HeaterConfig next{};
  if (!unpackHeaterConfig(packet.data, next)) return false;
  if (heaterSession_ && heaterSession_ != packet.session && heaterJobId_) {
    finishHeaterJob(HeaterProgress::Unconfirmed);
  }
  heaterConfig_ = next;
  heaterSession_ = packet.session;
  heaterRevision_ = packet.revision;
  heaterStatusAt_ = millis();
  heaterIntervalSupported_ = packet.data.burst >> 2;
  heaterOutputs_ = heaterIntervalSupported_ ? packet.detail >> 4 : 0;
  if (heaterJobId_ && packet.id == heaterJobId_) {
    const auto progress = static_cast<HeaterProgress>(packet.detail & HeaterProgressMask);
    switch (progress) {
      case HeaterProgress::Queued:
      case HeaterProgress::Sending:
      case HeaterProgress::Pausing: {
        heaterAccepted_ = true;
        auto& job = heaterJobs_[heaterJobId_ % HouseJobCapacity];
        job.progress = progress == HeaterProgress::Queued ? HeaterProgress::RelayAccepted : progress;
        job.burst = packet.data.burst & HeaterBurstMask;
        break;
      }
      case HeaterProgress::Sent:
      case HeaterProgress::Saved:
      case HeaterProgress::Failed:
      case HeaterProgress::Cancelled:
      case HeaterProgress::Unconfirmed:
      case HeaterProgress::Conflict:
      case HeaterProgress::Rejected:
        finishHeaterJob(progress);
        break;
      default:
        break;
    }
  }
  return true;
}

void LoraGateway::sendHeaterReply() {
  HeaterPacket reply{};
  reply.session = heaterSession_;
  reply.slot = lastPacket_.sequence;
  reply.revision = heaterRevision_;
  reply.kind = HeaterPacketKind::Reply;
  reply.data.burst = HeaterEventSupport;
  if (eventReply_ && eventToAck_) {
    reply.kind = HeaterPacketKind::EventAck;
    reply.id = eventToAck_;
  } else if (!eventReply_ && heaterJobId_ && !heaterAccepted_) {
    const auto& job = heaterJobs_[heaterJobId_ % HouseJobCapacity];
    reply.id = job.id;
    reply.revision = requestedHeaterRevision_;
    reply.kind = job.action ? HeaterPacketKind::Switch : HeaterPacketKind::Save;
    reply.detail = job.action;
    if (!job.action) reply.data = requestedHeaterConfig_;
  }
  if (!sealHeaterPacket(reply)) {
    ++replyErrors_;
    receiveMode();
    return;
  }
  radio_.send(&reply, sizeof(reply));
  state_ = State::Reply;
}

bool LoraGateway::poll() {
  radio_.poll();
  const uint32_t now = millis();
  if (heaterJobId_ && now - heaterJobAt_ >= 90000) finishHeaterJob(HeaterProgress::Unconfirmed);
  const auto result = radio_.result();
  switch (state_) {
    case State::Configure:
      if (result == Radio::Result::Ok) receiveMode();
      if (result == Radio::Result::Failed && now - stateAt_ >= 2000) configure();
      break;
    case State::SetReceiver:
      if (result == Radio::Result::Ok) {
        state_ = State::Listen;
        stateAt_ = now;
      } else if (result == Radio::Result::Failed) {
        configure();
      }
      break;
    case State::Listen:
      if (result == Radio::Result::Failed) {
        configure();
        break;
      }
      if (receivePacket()) return true;
      if (state_ == State::Listen && now - stateAt_ >= LoraLinkTimeoutMs && !online()) configure();
      break;
    case State::WaitToReply:
      if (now - lastPacketAt_ >= 1500) {
        ++replyErrors_;
        receiveMode();
      } else if (now - lastPacketAt_ >= LoraReplyDelayMs) {
        radio_.sendMode();
        state_ = State::SetSender;
      }
      break;
    case State::SetSender:
      if (result == Radio::Result::Failed || now - lastPacketAt_ >= 1500) {
        ++replyErrors_;
        receiveMode();
      } else if (result == Radio::Result::Ok) {
        if (heaterReply_) {
          sendHeaterReply();
          break;
        }
        LoraAck ack = lastPacket_;
        ack.tag = lastPacket_.tag == LoraProbeTag ? LoraProbeAckTag : LoraAckTag;
        radio_.send(&ack, sizeof(ack));
        state_ = State::Reply;
      }
      break;
    case State::Reply:
      if (result == Radio::Result::Ok) {
        ++repliesSent_;
        state_ = State::Turnaround;
        stateAt_ = now;
      } else if (result == Radio::Result::Failed) {
        ++replyErrors_;
        receiveMode();
      }
      break;
    case State::Turnaround:
      if (now - stateAt_ >= 100) receiveMode();
      break;
  }
  return false;
}

bool LoraGateway::heaterLinkOnline() const {
  return heaterSession_ && millis() - heaterStatusAt_ < 4 * LoraProbeIntervalMs;
}

void LoraGateway::finishHeaterJob(HeaterProgress progress) {
  auto& job = heaterJobs_[heaterJobId_ % HouseJobCapacity];
  job.progress = progress;
  job.revision = heaterRevision_;
  heaterJobId_ = 0;
  heaterAccepted_ = false;
}

void LoraGateway::showHeaters(WebServer& web, const String& csrf) const {
  web.sendHeader("Cache-Control", "no-store");
  web.setContentLength(CONTENT_LENGTH_UNKNOWN);
  web.send(200, "text/html; charset=utf-8", "");
  web.sendContent_P(PageStart);
  web.sendContent_P(PSTR("Greenhouse heaters"));
  web.sendContent_P(PageStyleAndBody);
  web.sendContent_P(PSTR("<header><nav><strong>Greenhouse</strong><a href='/history'>Dashboard</a>"
                         "<a href='/lora'>LoRa link</a></nav></header><main><h1>Greenhouse heaters</h1>"));
  if (heaterLinkOnline()) {
    showHeaterForms(web, csrf, heaterConfig_, heaterSession_, heaterRevision_, heaterIntervalSupported_);
  } else {
    web.sendContent_P(PSTR("<p>Waiting for heater settings from the greenhouse relay.</p>"
                           "<p><a href='/heaters'>Refresh after the next relay probe</a></p>"));
  }
  web.sendContent_P(PSTR("</main></body></html>"));
  web.sendContent("");
}

void LoraGateway::heaterStatus(WebServer& web) const {
  sendHeaterJobs(web, heaterJobs_, HouseJobCapacity);
}

bool LoraGateway::authorizeHeaterJob(WebServer& web) const {
  web.sendHeader("Cache-Control", "no-store");
  if (!heaterLinkOnline()) {
    web.send(503, "text/plain", "The greenhouse heater link is offline.");
    return false;
  }
  if (web.arg("session") != String(heaterSession_) || web.arg("revision") != String(heaterRevision_)) {
    web.send(409, "text/plain", "Heater settings changed on the relay. Reload the page and review the current values.");
    return false;
  }
  if (heaterJobId_) {
    web.send(409, "text/plain", "A command is already pending. Wait for its result before sending another.");
    return false;
  }
  return true;
}

void LoraGateway::queueHeaterJob(WebServer& web, uint8_t action, const HeaterConfig* settings) {
  if (++nextHeaterJob_ == 0) ++nextHeaterJob_;
  heaterJobId_ = nextHeaterJob_;
  heaterAccepted_ = false;
  heaterJobAt_ = millis();
  requestedHeaterRevision_ = heaterRevision_;
  if (settings) {
    requestedHeaterConfig_ = packHeaterConfig(*settings);
    if (!heaterIntervalSupported_) requestedHeaterConfig_.burst = 0;
  }
  heaterJobs_[heaterJobId_ % HouseJobCapacity] = {heaterJobId_, HeaterProgress::AwaitingRelay, action, 0, 0};
  sendHeaterJobAccepted(web, heaterJobId_);
}

void LoraGateway::saveHeaters(WebServer& web) {
  if (!authorizeHeaterJob(web)) return;
  HeaterConfig settings{};
  if (readHeaterForm(web, settings)) queueHeaterJob(web, 0, &settings);
}

void LoraGateway::switchHeater(WebServer& web) {
  if (!authorizeHeaterJob(web)) return;
  uint8_t action;
  if (!readHeaterAction(web, action)) return;
  if (!heaterConfig_.codes[action - 1].bits) {
    web.send(400, "text/plain", "Save a code for this action first.");
    return;
  }
  queueHeaterJob(web, action);
}

void LoraGateway::sendStatus(WebServer& web) const {
  String page;
  page.reserve(3700);
  page += F("<!doctype html><html lang='en'><head><meta charset='utf-8'>"
            "<meta name='viewport' content='width=device-width, initial-scale=1'>"
            "<meta http-equiv='refresh' content='10'><title>LoRa link · Greenhouse</title>"
            "<style>body{font:1rem system-ui;max-width:48rem;margin:auto;padding:1rem;"
            "background:#f5f7f5;color:#18251e}a{color:#246448}section{background:white;"
            "padding:1rem 1.25rem;margin:1rem 0;border-radius:12px}dl{display:grid;"
            "grid-template-columns:1fr auto;gap:.55rem 1rem}dd{margin:0;text-align:right;"
            "font-variant-numeric:tabular-nums}h2{font-size:1.15rem}</style></head>"
            "<body><nav><a href='/history'>Dashboard</a> · <a href='/heaters'>Heaters</a> · <a href='/settings'>Settings</a></nav>"
            "<h1>LoRa link</h1><p role='status'>");
  page += heard() ? (online() ? F("Link online") : F("Link offline. Showing last report.")) :
                    F("Waiting for the first relay packet");
  page += remoteTunnelConnected() ? F("</p><p style='color:#246448'>Remote connected</p>") :
                                    F("</p><p style='color:#a12722'>Remote not connected</p>");
  page += F("<section><h2>Radio link</h2><p>869.525 MHz · SF7 · 125 kHz · report every 30 s</p>");
  if (heard()) {
    page += F("<dl>");
    if (lastProbeSequence_) {
      addMetric(page, F("Probes received / relay probe sequence"), String(probesReceived_) + " / " + lastProbeSequence_);
    }
    addMetric(page, F("Uplink RSSI"), withUnit(uplinkRssi_, " dBm"));
    addMetric(page, F("Uplink SNR"), withUnit(uplinkSnr_, " dB"));
    addMetric(page, F("Last confirmed downlink RSSI"),
              last_.downlinkRssi ? withUnit(last_.downlinkRssi, " dBm") : String("—"));
    addMetric(page, F("Last confirmed downlink SNR"),
              last_.downlinkRssi ? withUnit(last_.downlinkSnr, " dB") : String("—"));
    addMetric(page, F("Reports received / relay sequence"), String(received_) + " / " + last_.sequence);
    addMetric(page, F("Sensor reports missing through last sequence"), String(last_.sequence - received_));
    addMetric(page, F("Gateway replies accepted by radio"), String(repliesSent_));
    addMetric(page, F("Gateway reply errors"), String(replyErrors_));
    page += F("</dl><p>Gateway counters start at gateway boot or relay restart. Missing reports include "
              "reports sent before the gateway started.</p>");
  }
  if (last_.sequence) {
    page += F("</section><section><h2>Remote ESP32 and BLE sensor</h2><dl>");
    addMetric(page, F("Relay ID"), String(last_.node, HEX));
    addMetric(page, F("Relay boot session"), String(last_.session, HEX));
    addMetric(page, F("Relay uptime at report"), withUnit(last_.uptimeSeconds, " s"));
    addMetric(page, F("Relay free heap"), withUnit(last_.freeHeap, " bytes"));
    addMetric(page, F("Relay transmission errors"), String(last_.transmitErrors));
    addMetric(page, F("Replies confirmed by relay"), String(last_.acknowledgements));
    addMetric(page, F("BLE signal at relay"), last_.bleRssi ? withUnit(last_.bleRssi, " dBm") : String("—"));
    addMetric(page, F("BLE temperature age at report"),
              last_.bleAgeSeconds == UINT16_MAX ? String("—") : withUnit(last_.bleAgeSeconds, " s"));
    addMetric(page, F("Thermometer battery"),
              last_.battery == UnknownBatteryPercent ? String("—") : withUnit(last_.battery, "%"));
    page += F("</dl>");
  }
  page += F("</section></body></html>");
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "text/html; charset=utf-8", page);
}

}  // namespace gh

#endif
