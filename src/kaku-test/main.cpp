#include <Arduino.h>
#include <Preferences.h>
#include <algorithm>
#include <driver/rmt.h>
#include <freertos/ringbuf.h>
#include <inttypes.h>

#include "CydDisplay.h"
#include "KakuProtocol.h"
#include "KakuTransmitter.h"

namespace {

constexpr gpio_num_t Input = GPIO_NUM_4;
constexpr gpio_num_t Output = GPIO_NUM_21;
constexpr rmt_channel_t ReceiveChannel = RMT_CHANNEL_0;
constexpr rmt_channel_t TransmitChannel = RMT_CHANNEL_4;
constexpr unsigned MemoryBlocks = 4;
constexpr uint16_t GapUs = 5500;
constexpr uint32_t RepeatWindowMs = 250;
constexpr uint32_t TraceUs = 12000;
constexpr unsigned HistorySize = 4;
constexpr char HistoryKey[] = "history";

CydDisplay display;
kaku::Transmitter transmitter;
Preferences storage;
RingbufHandle_t receiveBuffer = nullptr;
bool storageReady;
bool ready;
bool transmitterReady;
uint64_t history[HistorySize];
bool historySaved;
uint32_t bursts;
uint32_t lastStatsAt;
uint32_t lastTraceAt;
bool haveLiveCapture;
kaku::Frame candidate{};
uint32_t candidateAt;
bool haveCandidate;
bool acceptedBurst;
kaku::Frame replayed{};
uint32_t replayedAt;
bool awaitingReplay;
char commandLine[32];
size_t commandLength;
bool commandOverflow;

uint64_t pack(const kaku::Frame& frame) {
  return (uint64_t(frame.format) << 40) | (uint64_t(frame.dimLevel) << 32) | frame.code;
}

kaku::Frame unpack(uint64_t saved) {
  return {static_cast<uint32_t>(saved), static_cast<kaku::Format>(saved >> 40),
          static_cast<uint8_t>(saved >> 32)};
}

void loadHistory() {
  if (!storageReady) return;
  if (storage.isKey(HistoryKey) && storage.getBytesLength(HistoryKey) == sizeof(history) &&
      storage.getBytes(HistoryKey, history, sizeof(history)) == sizeof(history)) {
    bool end = false;
    for (auto& value : history) {
      end = end || !kaku::valid(unpack(value));
      if (end) value = 0;
    }
    historySaved = true;
    return;
  }
  std::fill(history, history + HistorySize, 0);
  const uint64_t previous = storage.getULong64("last", 0);
  if (kaku::valid(unpack(previous))) {
    history[0] = previous;
    historySaved = true;
  }
}

void remember(const kaku::Frame& frame) {
  std::move_backward(history, history + HistorySize - 1, history + HistorySize);
  history[0] = pack(frame);
  historySaved = storageReady && storage.putBytes(HistoryKey, history, sizeof(history)) == sizeof(history);
}

bool startReceiver() {
  pinMode(Input, INPUT);
  rmt_config_t config = RMT_DEFAULT_CONFIG_RX(Input, ReceiveChannel);
  config.mem_block_num = MemoryBlocks;
  config.rx_config.idle_threshold = GapUs;
  if (rmt_config(&config) != ESP_OK || rmt_driver_install(ReceiveChannel, 4096, 0) != ESP_OK) return false;
  if (rmt_get_ringbuf_handle(ReceiveChannel, &receiveBuffer) == ESP_OK && receiveBuffer &&
      rmt_rx_start(ReceiveChannel, true) == ESP_OK) return true;
  rmt_driver_uninstall(ReceiveChannel);
  receiveBuffer = nullptr;
  return false;
}

void formatCode(const kaku::Frame& frame, char (&code)[20]) {
  if (frame.format == kaku::Format::Classic) {
    snprintf(code, sizeof(code), "0x%03" PRIX32, frame.code);
  } else if (frame.format == kaku::Format::Dimmer) {
    snprintf(code, sizeof(code), "0x%08" PRIX32 "%X", frame.code, static_cast<unsigned>(frame.dimLevel));
  } else {
    snprintf(code, sizeof(code), "0x%08" PRIX32, frame.code);
  }
}

void formatAction(const kaku::Frame& frame, char (&action)[10]) {
  const bool classic = frame.format == kaku::Format::Classic;
  const bool on = frame.code & (classic ? 0x800 : 0x10);
  if (frame.format == kaku::Format::Dimmer) {
    snprintf(action, sizeof(action), "DIM %u", static_cast<unsigned>(frame.dimLevel));
  } else {
    snprintf(action, sizeof(action), "%s%s", !classic && (frame.code & 0x20) ? "ALL " : "", on ? "ON" : "OFF");
  }
}

void printHistory() {
  Serial.print("KaKu history (newest first)\r\n");
  for (unsigned i = 0; i < HistorySize; ++i) {
    if (!history[i]) {
      Serial.printf("%u  (empty)\r\n", i + 1);
      continue;
    }
    const auto frame = unpack(history[i]);
    char code[20];
    char action[10];
    formatCode(frame, code);
    formatAction(frame, action);
    if (frame.format == kaku::Format::Classic) {
      Serial.printf("%u  %s  House %c Unit %u  %s\r\n", i + 1, code, 'A' + (frame.code & 15),
                    static_cast<unsigned>(((frame.code >> 4) & 15) + 1), action);
    } else {
      Serial.printf("%u  %s  ID %" PRIu32 " Unit %u  %s\r\n", i + 1, code, frame.code >> 6,
                    static_cast<unsigned>((frame.code & 15) + 1), action);
    }
  }
  if (history[0] && !historySaved) Serial.print("WARNING history is in RAM only\r\n");
}

void sendEntry(const kaku::Frame& frame, const char* code) {
  if (!transmitterReady) {
    Serial.print("ERROR GPIO21 transmitter unavailable\r\n");
    return;
  }
  const esp_err_t result = transmitter.send(frame, true);
  if (result == ESP_OK) {
    replayed = frame;
    replayedAt = millis();
    awaitingReplay = true;
    Serial.printf("OK sent %s (%u frames on GPIO21)\r\n", code, kaku::Transmitter::Repeats);
  } else {
    Serial.printf("ERROR transmit failed: %s\r\n", esp_err_to_name(result));
  }
}

void runCommand(const char* line) {
  if (strcmp(line, "help") == 0) {
    Serial.print("help - list commands\r\nlist - show the four most recent KaKu messages\r\n"
                 "last - show the latest code\r\n"
                 "send [1-4] - transmit a history entry 3 times (default: 1)\r\n");
    return;
  }
  if (strcmp(line, "list") == 0) {
    printHistory();
    return;
  }
  unsigned slot = 0;
  const bool numberedSend = strncmp(line, "send ", 5) == 0;
  if (numberedSend) {
    if (line[5] < '1' || line[5] >= '1' + HistorySize || line[6]) {
      Serial.print("ERROR use send 1 through send 4\r\n");
      return;
    }
    slot = line[5] - '1';
  }
  const bool sending = numberedSend || strcmp(line, "send") == 0;
  if (!sending && strcmp(line, "last") != 0) {
    Serial.print("ERROR unknown command. Type help.\r\n");
    return;
  }
  if (!history[slot]) {
    Serial.printf("ERROR history entry %u is empty\r\n", slot + 1);
    return;
  }
  const auto frame = unpack(history[slot]);
  char code[20];
  formatCode(frame, code);
  if (sending) sendEntry(frame, code);
  else Serial.printf("LAST %s\r\n", code);
}

void pollSerial() {
  for (unsigned i = 0; i < 64 && Serial.available(); ++i) {
    const char key = Serial.read();
    if (key == '\r' || key == '\n') {
      if (commandOverflow) {
        Serial.print("ERROR command too long\r\n");
      } else if (commandLength) {
        commandLine[commandLength] = '\0';
        runCommand(commandLine);
      }
      commandLength = 0;
      commandOverflow = false;
      return;
    } else if (commandLength < sizeof(commandLine) - 1 && key >= ' ' && key <= '~') {
      commandLine[commandLength++] = key;
    } else {
      commandOverflow = true;
    }
  }
}

void drawHeader() {
  display.setTextWrap(false);
  display.fillScreen(TFT_BLACK);
  display.fillRect(0, 0, display.width(), 33, 0x1268);
  display.setTextSize(2);
  display.setTextColor(TFT_WHITE, 0x1268);
  display.drawString("KaKu RF test", 12, 9);
  display.setTextSize(1);
  display.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  display.drawString("433.92 MHz | RX4 TX21", 12, 220);
}

void drawHistory() {
  display.fillRect(0, 33, display.width(), 110, TFT_BLACK);
  display.setTextSize(1);
  display.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  const char* heading = !ready ? "Receiver error" : history[0] ? "RECEIVED  |  NEWEST FIRST" : "Press a button on your remote";
  display.drawString(heading, 12, 37);
  if (history[0]) {
    display.setTextColor(historySaved ? TFT_GREEN : TFT_YELLOW, TFT_BLACK);
    display.drawString(historySaved ? "Saved" : "RAM only", 219, 37);
  }
  display.setTextSize(2);
  for (unsigned i = 0; i < HistorySize; ++i) {
    const int y = 52 + 21 * i;
    char number[] = {static_cast<char>('1' + i), '\0'};
    display.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    display.drawString(number, 12, y);
    if (!history[i]) {
      display.drawString("-", 36, y);
      continue;
    }
    const auto frame = unpack(history[i]);
    char code[20];
    char action[10];
    formatCode(frame, code);
    formatAction(frame, action);
    display.setTextColor(i == 0 ? TFT_CYAN : TFT_WHITE, TFT_BLACK);
    display.drawString(code, 36, y);
    display.drawString(action, 177, y);
  }
}

void drawWaveform(const uint16_t* widths, size_t count, const char* label) {
  constexpr int Left = 12;
  constexpr int Top = 143;
  constexpr int High = 159;
  constexpr int Low = 196;
  constexpr const char* Labels[] = {"0", "4", "8", "12 ms"};
  const int width = display.width() - 2 * Left;
  display.fillRect(0, Top, display.width(), 74, TFT_BLACK);
  display.setTextSize(1);
  display.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
  display.drawString(label, Left, Top);
  for (unsigned tick = 0; tick <= 3; ++tick) {
    const int x = Left + (width - 1) * tick / 3;
    display.drawFastVLine(x, High, Low - High + 1, 0x3186);
    display.drawString(Labels[tick], x - (tick == 3 ? 29 : 0), 201);
  }

  uint32_t elapsed = 0;
  int x = Left;
  int previousY = High;
  for (size_t i = 0; i < count && elapsed < TraceUs; ++i) {
    const int y = i % 2 == 0 ? High : Low;
    elapsed = std::min(TraceUs, elapsed + widths[i]);
    const int end = Left + (width - 1) * elapsed / TraceUs;
    if (i) display.drawLine(x, previousY, x, y, TFT_CYAN);
    display.drawLine(x, y, end, y, TFT_CYAN);
    previousY = y;
    x = end;
  }
}

bool confirmCapture(const kaku::Frame& frame) {
  const uint32_t now = millis();
  const bool repeat = haveCandidate && frame == candidate && now - candidateAt <= RepeatWindowMs;
  candidate = frame;
  candidateAt = now;
  haveCandidate = true;
  if (!repeat) acceptedBurst = false;
  if (!repeat || acceptedBurst) return false;
  acceptedBurst = true;
  return true;
}

bool pollReceiver() {
  size_t bytes = 0;
  auto* items = static_cast<rmt_item32_t*>(xRingbufferReceive(receiveBuffer, &bytes, 0));
  if (!items) return false;

  uint16_t widths[2 * MemoryBlocks * 64];
  size_t count = 0;
  bool finished = false;
  auto addPulse = [&](unsigned duration, bool high) {
    if (finished) return;
    if (!duration || (!high && duration >= GapUs)) {
      finished = true;
      return;
    }
    if (count == 0 && !high) return;
    if (count == sizeof(widths) / sizeof(*widths) || high != (count % 2 == 0)) {
      finished = true;
      count = 0;
      return;
    }
    widths[count++] = duration;
  };

  for (size_t i = 0; i < bytes / sizeof(*items) && !finished; ++i) {
    addPulse(items[i].duration0, items[i].level0);
    addPulse(items[i].duration1, items[i].level1);
  }
  vRingbufferReturnItem(receiveBuffer, items);
  ++bursts;

  // The RMT receiver sometimes includes the truncated final low time and
  // sometimes terminates the last symbol with a zero duration.
  if (count % 2 == 0 && count) --count;
  kaku::Frame frame;
  if (kaku::decode(widths, count, frame) && confirmCapture(frame)) {
    const bool ownReplay = awaitingReplay && millis() - replayedAt <= RepeatWindowMs && frame == replayed;
    if (ownReplay) {
      char code[20];
      formatCode(frame, code);
      Serial.printf("REPLAY RECEIVED %s\r\n", code);
    } else {
      remember(frame);
      printHistory();
      drawHistory();
    }
    const size_t frameWidth = frame.format == kaku::Format::Classic ? 49 :
                              frame.format == kaku::Format::Dimmer ? 147 : 131;
    drawWaveform(widths + count - frameWidth, frameWidth, ownReplay ? "Replay received" : "Accepted burst");
    haveLiveCapture = true;
  } else if (!haveLiveCapture && count >= 9 && millis() - lastTraceAt >= 400) {
    lastTraceAt = millis();
    drawWaveform(widths, count, "Raw burst");
  }
  return true;
}

}  // namespace

void setup() {
  Serial.begin(115200);
  display.beginDisplay();
  drawHeader();
  storageReady = storage.begin("kaku-rx", false);
  ready = startReceiver();
  transmitterReady = transmitter.begin(Output, TransmitChannel);
  loadHistory();
  drawHistory();
  drawWaveform(nullptr, 0, "Waiting for RF pulses");
  if (history[0]) printHistory();
  Serial.printf("KaKu RX GPIO4 | TFT %dx%d | receiver %s | storage %s\r\n", display.width(), display.height(),
                ready ? "ready" : "error", storageReady ? "ready" : "error");
  Serial.printf("KaKu TX GPIO21 | %s | Type help for commands\r\n", transmitterReady ? "ready" : "error");
}

void loop() {
  if (ready) {
    for (unsigned burst = 0; burst < 8 && pollReceiver(); ++burst) {}
  }
  pollSerial();
  const uint32_t now = millis();
  if (awaitingReplay && now - replayedAt > RepeatWindowMs) awaitingReplay = false;
  if (ready && now - lastStatsAt >= 1000) {
    lastStatsAt = now;
    char stats[32];
    snprintf(stats, sizeof(stats), "RF bursts: %-8" PRIu32, bursts);
    display.setTextSize(1);
    display.setTextColor(TFT_LIGHTGREY, TFT_BLACK);
    display.drawString(stats, 151, 220);
  }
  delay(2);
}
