#include <Arduino.h>
#include <M5Unified.h>

namespace {

constexpr char RadioConfig[] = "at+set_config=lorap2p:869525000:7:0:1:8:5";
constexpr char SendMode[] = "at+set_config=lorap2p:transfer_mode:2";
constexpr char ReceiveMode[] = "at+set_config=lorap2p:transfer_mode:1";
constexpr uint16_t WalkPacketCount = 600;
constexpr uint16_t GreenhousePacketCount = 60;
constexpr uint16_t WalkIntervalMs = 2000;
constexpr uint16_t GreenhouseIntervalMs = 30000;
constexpr uint32_t AckTimeoutMs = 500;
constexpr uint32_t RadioTurnaroundMs = 75;
constexpr uint32_t ReplyWindowMs = 1500;
constexpr uint16_t MissesBeforeReconfigure = 3;

enum class RadioState { Configure, SetSender, Ready, Sending, Turnaround, SetReceiver, Listening };
HardwareSerial radio(2);
RadioState radioState = RadioState::Configure;
uint16_t intervalMs = WalkIntervalMs;
uint32_t runId = 0;
uint16_t sent = 0;
uint16_t accepted = 0;
uint16_t replies = 0;
uint16_t consecutiveMisses = 0;
int replyRssi = 0;
int replySnr = 0;
uint32_t nextPacketAt = 0;
uint32_t ackDeadline = 0;
uint32_t replyDeadline = 0;
uint32_t nextCommandAt = 0;
bool running = false;
bool restartRequested = false;
bool redraw = true;
char line[96];
size_t lineLength = 0;
bool lineOverflow = false;

bool due(uint32_t now, uint32_t deadline) {
  return static_cast<int32_t>(now - deadline) >= 0;
}

uint16_t packetCount() {
  return intervalMs == WalkIntervalMs ? WalkPacketCount : GreenhousePacketCount;
}

void finishExchange(bool receivedReply = false) {
  if (receivedReply) {
    if (consecutiveMisses) {
      Serial.printf("Link recovered after %u consecutive misses.\r\n", consecutiveMisses);
    }
    consecutiveMisses = 0;
  } else {
    ++consecutiveMisses;
    Serial.printf("No reply for packet %u (%u consecutive misses).\r\n", sent, consecutiveMisses);
  }
  if (consecutiveMisses && consecutiveMisses % MissesBeforeReconfigure == 0) {
    Serial.println("Reconfiguring WisNode 2 after missed replies.");
    radioState = RadioState::Configure;
  } else {
    radioState = RadioState::SetSender;
  }
  nextCommandAt = millis();
  if (sent == packetCount()) {
    running = false;
    Serial.printf("Run %08lX finished: sent %u, accepted %u, replies %u\r\n",
                  static_cast<unsigned long>(runId), sent, accepted, replies);
  }
  redraw = true;
}

void handleLine(const char* text) {
  if (strcmp(text, "Initialization OK") == 0) {
    radioState = RadioState::Configure;
    nextCommandAt = millis();
  } else if (strncmp(text, "OK", 2) == 0) {
    switch (radioState) {
      case RadioState::Configure:
        radioState = RadioState::SetSender;
        nextCommandAt = millis();
        break;
      case RadioState::SetSender:
        radioState = RadioState::Ready;
        if (!running) Serial.println("WisNode 2 ready.");
        break;
      case RadioState::Sending:
        ++accepted;
        radioState = RadioState::Turnaround;
        nextCommandAt = millis() + RadioTurnaroundMs;
        break;
      case RadioState::SetReceiver:
        radioState = RadioState::Listening;
        break;
      default:
        break;
    }
  } else if (strncmp(text, "ERROR", 5) == 0) {
    Serial.printf("WisNode UART received: %s\r\n", text);
    if (radioState == RadioState::Sending) finishExchange();
  } else if (radioState == RadioState::Listening) {
    int rssi, snr, consumed = 0;
    unsigned length, sequence;
    unsigned long replyRun;
    if (sscanf(text, "at+recv=%d,%d,%u:47485241%8lx%4x%n",
               &rssi, &snr, &length, &replyRun, &sequence, &consumed) == 5 &&
        consumed && text[consumed] == '\0' && length == 10 && replyRun == runId && sequence == sent) {
      ++replies;
      replyRssi = rssi;
      replySnr = snr;
      Serial.printf("Reply %u: RSSI %d dBm, SNR %d dB\r\n", sequence, rssi, snr);
      finishExchange(true);
    } else {
      return;
    }
  } else {
    return;
  }
  redraw = true;
}

void pollRadio() {
  while (radio.available()) {
    const char ch = radio.read();
    if (ch == '\r' || ch == '\n') {
      if (!lineOverflow && lineLength) {
        line[lineLength] = '\0';
        handleLine(line);
      }
      lineLength = 0;
      lineOverflow = false;
    } else if (lineLength < sizeof(line) - 1 && !lineOverflow) {
      line[lineLength++] = ch;
    } else {
      lineOverflow = true;
    }
  }

  const uint32_t now = millis();
  if (radioState == RadioState::Sending && due(now, ackDeadline)) {
    Serial.printf("No RAK811 acknowledgement for packet %u\r\n", sent);
    finishExchange();
  }
  if ((radioState == RadioState::Turnaround || radioState == RadioState::SetReceiver ||
       radioState == RadioState::Listening) && due(now, replyDeadline)) {
    finishExchange();
  }
  if (radioState == RadioState::Turnaround && due(now, nextCommandAt)) {
    radioState = RadioState::SetReceiver;
  }
  if (!due(now, nextCommandAt)) return;
  switch (radioState) {
    case RadioState::Configure:
      Serial.printf("WisNode UART sending: %s\r\n", RadioConfig);
      radio.println(RadioConfig);
      nextCommandAt = now + 2000;
      break;
    case RadioState::SetSender:
      radio.println(SendMode);
      nextCommandAt = now + AckTimeoutMs;
      break;
    case RadioState::SetReceiver:
      radio.println(ReceiveMode);
      nextCommandAt = now + AckTimeoutMs;
      break;
    default:
      break;
  }
}

void startRun() {
  do {
    runId = esp_random();
  } while (!runId);
  sent = accepted = replies = consecutiveMisses = 0;
  running = true;
  restartRequested = false;
  nextPacketAt = millis();
  Serial.printf("Run %08lX, %u packets every %u ms\r\n",
                static_cast<unsigned long>(runId), packetCount(), intervalMs);
  redraw = true;
}

void sendPacket(uint32_t now) {
  ++sent;
  // GHRT, run ID, sequence, total, interval ms, temperature and humidity in hundredths, battery %.
  // The RAK811 accepts hex; field widths encode big-endian integers.
  char command[72];
  snprintf(command, sizeof(command), "at+send=lorap2p:47485254%08lX%04X%04X%04X%04X%04X%02X",
           static_cast<unsigned long>(runId), static_cast<unsigned>(sent), static_cast<unsigned>(packetCount()),
           static_cast<unsigned>(intervalMs), 1980U + sent % 10, 5820U, 86U);
  radio.println(command);
  radioState = RadioState::Sending;
  ackDeadline = now + AckTimeoutMs;
  replyDeadline = now + ReplyWindowMs;
  nextPacketAt = now + intervalMs;
  redraw = true;
}

M5Canvas displayRow(&M5.Display);

void drawRow(unsigned row, int size, uint16_t color, const char* text) {
  static char previousText[7][40] = {};
  static uint16_t previousColor[7] = {};
  if (previousColor[row] == color && strcmp(previousText[row], text) == 0) return;

  snprintf(previousText[row], sizeof(previousText[row]), "%s", text);
  previousColor[row] = color;
  displayRow.fillSprite(TFT_BLACK);
  displayRow.setTextSize(size);
  displayRow.setTextColor(color);
  displayRow.setCursor(10, (32 - 8 * size) / 2);
  displayRow.print(text);
  displayRow.pushSprite(0, 8 + row * 32);
}

void draw() {
  char text[40];
  drawRow(0, 3, TFT_CYAN, "LoRa range test");

  if (!running && radioState != RadioState::Ready && !runId) {
    drawRow(1, 2, TFT_YELLOW, "Waiting for WisNode 2");
  } else {
    snprintf(text, sizeof(text), "%u packets every %u s", packetCount(), intervalMs / 1000);
    drawRow(1, 2, TFT_WHITE, text);
  }

  snprintf(text, sizeof(text), "Sent %u/%u", sent, packetCount());
  drawRow(2, 3, TFT_WHITE, text);
  snprintf(text, sizeof(text), "Replies %u/%u", replies, sent);
  drawRow(3, 3, TFT_GREEN, text);

  if (consecutiveMisses) {
    snprintf(text, sizeof(text), "%u missed in row", consecutiveMisses);
    drawRow(4, 3, TFT_YELLOW, text);
  } else if (replies) {
    snprintf(text, sizeof(text), "%d dBm   SNR %d dB", replyRssi, replySnr);
    drawRow(4, 2, TFT_WHITE, text);
  } else {
    drawRow(4, 2, TFT_WHITE, "");
  }

  if (runId) {
    snprintf(text, sizeof(text), "Run %08lX  %s", static_cast<unsigned long>(runId),
             running ? "live" : "done");
    drawRow(5, 2, TFT_WHITE, text);
  } else {
    drawRow(5, 2, TFT_WHITE, "");
  }

  drawRow(6, 2, TFT_CYAN, "A: New run  B: Interval");
  redraw = false;
}

}  // namespace

void setup() {
  Serial.begin(115200);
  auto config = M5.config();
  config.internal_spk = false;
  M5.begin(config);
  M5.Display.setRotation(1);
  M5.Display.fillScreen(TFT_BLACK);
  displayRow.setColorDepth(16);
  displayRow.createSprite(M5.Display.width(), 32);
  displayRow.setTextWrap(false);
  radio.begin(115200, SERIAL_8N1, 32, 33);
}

void loop() {
  M5.update();
  pollRadio();

  if (!running && M5.BtnB.wasPressed()) {
    intervalMs = intervalMs == WalkIntervalMs ? GreenhouseIntervalMs : WalkIntervalMs;
    redraw = true;
  }
  const bool usbStart = Serial.available() && Serial.read() == 's';
  if (M5.BtnA.wasPressed() || usbStart) restartRequested = true;
  if (restartRequested && radioState == RadioState::Ready) startRun();
  if (running && radioState == RadioState::Ready && due(millis(), nextPacketAt)) {
    sendPacket(millis());
  }
  if (redraw) draw();
  delay(2);
}
