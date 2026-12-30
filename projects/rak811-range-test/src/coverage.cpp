#include <Arduino.h>
#include <M5Unified.h>
#include <SD.h>
#include <SPI.h>
#include <lvgl.h>

#include "CoverageGps.h"
#include "GreenhouseLora.h"

namespace {

// At SF7/125 kHz with an eight-symbol preamble and CRC, a 16-byte probe
// takes 51.456 ms on air. 900 ms between send attempts gives about 5.7%.
constexpr uint32_t ProbeIntervalMs = 900;
constexpr uint32_t ReceiveTurnaroundMs = 75;
constexpr uint32_t ReplyWindowMs = 1100;
constexpr uint32_t RadioRetryMs = 1000;
constexpr int SdCs = 4;
constexpr int ScreenWidth = 320;
constexpr int ScreenHeight = 240;
constexpr char CsvHeader[] =
    "run,probe_seq,gps_utc,uptime_ms,latitude_deg,longitude_deg,gps_age_ms,satellites,"
    "gps_cn0_dbhz,gps_accuracy_m,result,uart_accepted,reply_seq,mac_received,uplink_rssi_dbm,"
    "uplink_snr_db,downlink_rssi_dbm,downlink_snr_db,round_trip_missing,round_trip_loss_pct,reply_ms\r\n";

enum class State { Configure, Configuring, SetSender, Ready, Sending, Turnaround, SetReceiver, Listening };
enum class RunRequest { None, Start, Stop };

struct Reply {
  uint32_t sequence;
  uint32_t macReceived;
  int uplinkRssi;
  int uplinkSnr;
  int downlinkRssi;
  int downlinkSnr;
};

gh::Rak811 radio(Serial2);
State state = State::Configure;
RunRequest request = RunRequest::None;
alignas(4) uint16_t displayBuffer[ScreenWidth * 24];
lv_obj_t* statusLabel;
lv_obj_t* sentLabel;
lv_obj_t* repliesLabel;
lv_obj_t* lossLabel;
lv_obj_t* upLabel;
lv_obj_t* downLabel;
lv_obj_t* gpsLabel;
lv_obj_t* satellitesLabel;
lv_obj_t* logLabel;
File logFile;
bool sdReady;
bool sdFailed;
char logPath[24];

uint32_t stateAt;
uint32_t nextConfigureAt;
uint32_t lastDrawAt;
uint32_t lastProbeAt;
uint32_t run;
bool sentEver;
bool running;
bool reportedRadio;
uint32_t sent;
uint32_t replies;
uint32_t misses;
bool uartAccepted;
coverageGps::Sample probeFix{};
Reply lastReply{};

bool due(uint32_t now, uint32_t deadline) {
  return static_cast<int32_t>(now - deadline) >= 0;
}

void write32(uint8_t* bytes, uint32_t value) {
  bytes[0] = value >> 24;
  bytes[1] = value >> 16;
  bytes[2] = value >> 8;
  bytes[3] = value;
}

uint32_t read32(const uint8_t* bytes) {
  return (static_cast<uint32_t>(bytes[0]) << 24) | (static_cast<uint32_t>(bytes[1]) << 16) |
         (static_cast<uint32_t>(bytes[2]) << 8) | bytes[3];
}

uint16_t read16(const uint8_t* bytes) {
  return (static_cast<uint16_t>(bytes[0]) << 8) | bytes[1];
}

bool probeActive() {
  return state == State::Sending || state == State::Turnaround ||
         state == State::SetReceiver || state == State::Listening;
}

void setSender() {
  radio.sendMode();
  state = State::SetSender;
}

void finishRun() {
  running = false;
  logFile.close();
  Serial.printf("# Run %08lX finished, %u probes, %u replies, %u without a reply\r\n",
                static_cast<unsigned long>(run), sent, replies, sent - replies);
}

void startRun() {
  do {
    run = esp_random();
    snprintf(logPath, sizeof(logPath), "/range-%08lX.csv", static_cast<unsigned long>(run));
  } while (!run || (sdReady && SD.exists(logPath)));
  sent = replies = misses = 0;
  lastReply = {};
  sdFailed = false;
  if (sdReady) {
    logFile = SD.open(logPath, FILE_WRITE);
    if (!logFile || logFile.print(CsvHeader) != sizeof(CsvHeader) - 1) {
      logFile.close();
      sdFailed = true;
    } else {
      logFile.flush();
    }
  }
  running = true;
  Serial.printf("# Run %08lX started\r\n", static_cast<unsigned long>(run));
  Serial.print(CsvHeader);
}

void logProbe(uint32_t now, const char* result, const Reply* reply) {
  char latitude[16]{}, longitude[16]{}, age[12]{};
  if (probeFix.valid) {
    snprintf(latitude, sizeof(latitude), "%.6f", probeFix.latitude);
    snprintf(longitude, sizeof(longitude), "%.6f", probeFix.longitude);
    snprintf(age, sizeof(age), "%lu", static_cast<unsigned long>(probeFix.ageMs));
  }
  char satellites[12]{}, cn0[8]{}, accuracy[16]{}, signals[72] = ",,,,,", replyMs[12]{};
  if (probeFix.satellites >= 0) snprintf(satellites, sizeof(satellites), "%d", probeFix.satellites);
  if (probeFix.cn0 >= 0) snprintf(cn0, sizeof(cn0), "%d", probeFix.cn0);
  if (probeFix.accuracyMeters > 0) snprintf(accuracy, sizeof(accuracy), "%.1f", probeFix.accuracyMeters);
  if (reply) {
    snprintf(signals, sizeof(signals), "%u,%u,%d,%d,%d,%d", reply->sequence, reply->macReceived,
             reply->uplinkRssi, reply->uplinkSnr, reply->downlinkRssi, reply->downlinkSnr);
    snprintf(replyMs, sizeof(replyMs), "%u", now - lastProbeAt);
  }
  const unsigned missing = sent - replies;
  char line[256];
  snprintf(line, sizeof(line), "%08lX,%u,%s,%lu,%s,%s,%s,%s,%s,%s,%s,%u,%s,%u,%.2f,%s\r\n",
           static_cast<unsigned long>(run), sent, probeFix.valid ? probeFix.utc : "",
           static_cast<unsigned long>(lastProbeAt), latitude, longitude, age, satellites, cn0, accuracy, result,
           uartAccepted ? 1U : 0U, signals, missing, 100.0 * missing / sent, replyMs);
  Serial.print(line);
  if (logFile) {
    if (logFile.print(line) == strlen(line)) {
      logFile.flush();
    } else {
      logFile.close();
      sdFailed = true;
    }
  }
}

void finishProbe(uint32_t now, const char* result, const Reply* reply = nullptr) {
  if (reply) {
    ++replies;
    misses = 0;
    lastReply = *reply;
  } else {
    ++misses;
  }
  logProbe(now, result, reply);

  if (!uartAccepted || (misses && misses % 3 == 0)) {
    nextConfigureAt = now;
    state = State::Configure;
  } else {
    setSender();
  }
}

void sendProbe(uint32_t now) {
  uint8_t payload[16] = {'G', 'H', 'P', '3'};
  write32(payload + 4, run);
  write32(payload + 8, ++sent);
  write32(payload + 12, replies);
  probeFix = coverageGps::sample(now);
  uartAccepted = false;
  sentEver = true;
  lastProbeAt = now;
  radio.send(payload, sizeof(payload));
  state = State::Sending;
}

bool receiveReply(Reply& reply) {
  uint8_t payload[gh::Rak811::MaxPayload];
  const size_t size = radio.take(payload, sizeof(payload), reply.downlinkRssi, reply.downlinkSnr);
  if (size != 23 || memcmp(payload, "GHA3", 4) != 0 ||
      read32(payload + 4) != run || read32(payload + 8) != sent) return false;
  reply.sequence = read32(payload + 12);
  reply.macReceived = read32(payload + 16);
  reply.uplinkRssi = static_cast<int16_t>(read16(payload + 20));
  reply.uplinkSnr = static_cast<int8_t>(payload[22]);
  return reply.sequence > lastReply.sequence && reply.sequence <= reply.macReceived &&
         reply.macReceived <= sent && reply.uplinkRssi < 0 && reply.uplinkRssi >= -160 &&
         reply.uplinkSnr >= -40 && reply.uplinkSnr <= 30;
}

void serviceRadio(uint32_t now) {
  radio.poll();
  const auto result = radio.result();
  const bool timedOut = now - lastProbeAt >= ReplyWindowMs;
  switch (state) {
    case State::Configure:
      if (due(now, nextConfigureAt)) {
        radio.configure();
        state = State::Configuring;
      }
      break;
    case State::Configuring:
    case State::SetSender:
      if (result == gh::Rak811::Result::Failed) {
        nextConfigureAt = now + RadioRetryMs;
        state = State::Configure;
      } else if (result == gh::Rak811::Result::Ok) {
        if (state == State::Configuring) {
          setSender();
        } else {
          state = State::Ready;
          if (!reportedRadio) {
            Serial.println("# WisNode 2 P2P UART ready.");
            reportedRadio = true;
          }
        }
      }
      break;
    case State::Ready:
      break;
    case State::Sending:
      if (result == gh::Rak811::Result::Failed || timedOut) {
        finishProbe(now, "send_error");
      } else if (result == gh::Rak811::Result::Ok) {
        uartAccepted = true;
        stateAt = now;
        state = State::Turnaround;
      }
      break;
    case State::Turnaround:
      if (timedOut) finishProbe(now, "rx_setup_timeout");
      else if (now - stateAt >= ReceiveTurnaroundMs) {
        radio.receiveMode();
        state = State::SetReceiver;
      }
      break;
    case State::SetReceiver:
      if (result == gh::Rak811::Result::Failed || timedOut) {
        finishProbe(now, "rx_setup_timeout");
      } else if (result == gh::Rak811::Result::Ok) {
        state = State::Listening;
      }
      break;
    case State::Listening: {
      Reply reply{};
      if (receiveReply(reply)) finishProbe(now, "reply", &reply);
      else if (timedOut) finishProbe(now, "timeout");
      break;
    }
  }
}

lv_obj_t* label(lv_obj_t* parent, int x, int y, const lv_font_t* font,
                const char* text, uint32_t color = 0xf1f6fc) {
  auto* object = lv_label_create(parent);
  lv_obj_set_style_text_font(object, font, 0);
  lv_obj_set_style_text_color(object, lv_color_hex(color), 0);
  lv_obj_set_pos(object, x, y);
  lv_label_set_text(object, text);
  return object;
}

void button(lv_obj_t* parent, int x, const char* text, uint32_t color, lv_event_cb_t clicked) {
  auto* object = lv_button_create(parent);
  lv_obj_set_pos(object, x, 197);
  lv_obj_set_size(object, 145, 38);
  lv_obj_set_style_radius(object, 6, 0);
  lv_obj_set_style_shadow_width(object, 0, 0);
  lv_obj_set_style_bg_color(object, lv_color_hex(color), 0);
  lv_obj_set_style_bg_color(object, lv_color_hex(0x46647d), LV_STATE_PRESSED);
  lv_obj_center(label(object, 0, 0, &lv_font_montserrat_20, text));
  lv_obj_add_event_cb(object, clicked, LV_EVENT_CLICKED, nullptr);
}

void initDisplay() {
  lv_init();
  lv_tick_set_cb([]() -> uint32_t { return millis(); });
  auto* display = lv_display_create(M5.Display.width(), M5.Display.height());
  lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
  lv_display_set_buffers(display, displayBuffer, nullptr, sizeof(displayBuffer),
                         LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(display, [](lv_display_t* target, const lv_area_t* area, uint8_t* pixels) {
    M5.Display.pushImage(area->x1, area->y1, lv_area_get_width(area), lv_area_get_height(area),
                         reinterpret_cast<const lgfx::rgb565_t*>(pixels));
    lv_display_flush_ready(target);
  });
  auto* touch = lv_indev_create();
  lv_indev_set_type(touch, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(touch, [](lv_indev_t*, lv_indev_data_t* data) {
    const auto& point = M5.Touch.getDetail();
    if (point.isPressed() && point.x >= 0 && point.x < ScreenWidth &&
        point.y >= 0 && point.y < ScreenHeight) {
      data->point = {point.x, point.y};
      data->state = LV_INDEV_STATE_PRESSED;
    } else {
      data->state = LV_INDEV_STATE_RELEASED;
    }
  });

  auto* screen = lv_screen_active();
  lv_obj_remove_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(screen, lv_color_hex(0x101923), 0);
  label(screen, 10, 4, &lv_font_montserrat_26, "LoRa coverage", 0x7adce9);
  statusLabel = label(screen, 10, 35, &lv_font_montserrat_18, "", 0xa9bbc9);
  sentLabel = label(screen, 10, 55, &lv_font_montserrat_32, "");
  repliesLabel = label(screen, 160, 55, &lv_font_montserrat_32, "");
  lossLabel = label(screen, 10, 92, &lv_font_montserrat_22, "");
  upLabel = label(screen, 10, 119, &lv_font_montserrat_18, "");
  downLabel = label(screen, 160, 119, &lv_font_montserrat_18, "");
  gpsLabel = label(screen, 10, 143, &lv_font_montserrat_20, "");
  satellitesLabel = label(screen, 10, 169, &lv_font_montserrat_18, "", 0xa9bbc9);
  logLabel = label(screen, 205, 169, &lv_font_montserrat_18, "", 0xa9bbc9);
  button(screen, 10, "A New test", 0x17606b, [](lv_event_t*) { request = RunRequest::Start; });
  button(screen, 165, "B Stop", 0x384657, [](lv_event_t*) { request = RunRequest::Stop; });
}

template<typename... Args>
void updateLabel(lv_obj_t* object, const char* format, Args... args) {
  char text[64];
  snprintf(text, sizeof(text), format, args...);
  if (strcmp(lv_label_get_text(object), text) != 0) lv_label_set_text(object, text);
}

void updateDisplay(uint32_t now) {
  const auto fix = coverageGps::sample(now);
  if (run) {
    updateLabel(statusLabel, "%08lX  /  %s", static_cast<unsigned long>(run), running ? "Running" : "Stopped");
  } else {
    updateLabel(statusLabel, "%s", state == State::Ready ? "Ready  /  LoRa connected" : "Checking WisNode 2");
  }
  const auto* counterFont = sent < 10000 ? &lv_font_montserrat_32 :
                            sent < 10000000 ? &lv_font_montserrat_20 : &lv_font_montserrat_18;
  if (lv_obj_get_style_text_font(sentLabel, 0) != counterFont) {
    lv_obj_set_style_text_font(sentLabel, counterFont, 0);
    lv_obj_set_style_text_font(repliesLabel, counterFont, 0);
  }
  updateLabel(sentLabel, "TX %u", sent);
  updateLabel(repliesLabel, "RX %u", replies);
  const unsigned completed = sent - (probeActive() ? 1 : 0);
  const unsigned lost = completed - replies;
  updateLabel(lossLabel, "Loss %u (%.1f%%)", lost, completed ? 100.0 * lost / completed : 0.0);
  if (lastReply.sequence) {
    updateLabel(upLabel, "Up %d / %d", lastReply.uplinkRssi, lastReply.uplinkSnr);
    updateLabel(downLabel, "Down %d / %d", lastReply.downlinkRssi, lastReply.downlinkSnr);
  } else {
    updateLabel(upLabel, "%s", "Up --");
    updateLabel(downLabel, "%s", "Down --");
  }
  if (fix.valid) updateLabel(gpsLabel, "%.5f   %.5f", fix.latitude, fix.longitude);
  else updateLabel(gpsLabel, "%s", "GPS waiting for fix");
  if (fix.satellites >= 0 && fix.accuracyMeters > 0) {
    updateLabel(satellitesLabel, "Sat %d   Acc ~%.0f m", fix.satellites, fix.accuracyMeters);
  } else if (fix.satellites >= 0) {
    updateLabel(satellitesLabel, "Sat %d", fix.satellites);
  } else {
    updateLabel(satellitesLabel, "%s", "Sat --");
  }
  updateLabel(logLabel, "%s", logFile ? "Logging SD" : sdFailed ? "SD error" :
              !sdReady ? "No SD" : run ? "Log saved" : "SD ready");
}

}  // namespace

void setup() {
  Serial.begin(115200);
  auto config = M5.config();
  config.internal_spk = false;
  config.output_power = true;
  M5.begin(config);
  M5.Display.setRotation(0);
  coverageGps::begin();
  SPI.begin(18, 38, 23, SdCs);
  sdReady = SD.begin(SdCs, SPI, 10000000);
  radio.begin();
  initDisplay();
  Serial.printf("# LVGL %dx%d, rotation %u.\r\n", M5.Display.width(), M5.Display.height(), M5.Display.getRotation());
  Serial.println("# Core2 LoRa coverage logger ready. A starts a test and B stops it.");
  Serial.println(sdReady ? "# SD ready." : "# No SD card. Logging to USB only.");
  updateDisplay(millis());
}

void loop() {
  M5.update();
  const uint32_t now = millis();
  coverageGps::poll(now);
  serviceRadio(now);

  const int command = Serial.available() ? Serial.read() : -1;
  if (M5.BtnA.wasPressed() || command == 's') request = RunRequest::Start;
  if (M5.BtnB.wasPressed() || command == 'x') request = RunRequest::Stop;
  if (request != RunRequest::None && !probeActive()) {
    if (running) finishRun();
    if (request == RunRequest::Start) startRun();
    request = RunRequest::None;
  }
  if (running && state == State::Ready && (!sentEver || now - lastProbeAt >= ProbeIntervalMs)) {
    sendProbe(now);
  }
  if (now - lastDrawAt >= 250) {
    lastDrawAt = now;
    updateDisplay(now);
  }
  lv_timer_handler();
  delay(2);
}
