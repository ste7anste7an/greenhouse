#if defined(GREENHOUSE_LORA_GATEWAY) || defined(GREENHOUSE_LORA_RELAY)

#include "GreenhouseLora.h"

namespace gh {
namespace {

int hexDigit(char ch) {
  if (ch >= '0' && ch <= '9') return ch - '0';
  if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
  if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
  return -1;
}

}  // namespace

void Rak811::begin() {
  uart_.begin(115200, SERIAL_8N1, 32, 33);
}

void Rak811::command(const char* text) {
  commandAt_ = millis();
  result_ = Result::Pending;
  uart_.println(text);
}

void Rak811::queryVersion() {
  command("at+version");
}

void Rak811::configure() {
  command("at+set_config=lorap2p:869525000:7:0:1:8:5");
}

void Rak811::receiveMode() {
  command("at+set_config=lorap2p:transfer_mode:1");
}

void Rak811::sendMode() {
  command("at+set_config=lorap2p:transfer_mode:2");
}

void Rak811::send(const void* payload, size_t length) {
  char text[sizeof("at+send=lorap2p:") + 2 * MaxPayload] = "at+send=lorap2p:";
  if (length == 0 || length > MaxPayload) {
    result_ = Result::Failed;
    return;
  }
  constexpr char Digits[] = "0123456789ABCDEF";
  const auto* bytes = static_cast<const uint8_t*>(payload);
  size_t cursor = strlen(text);
  for (size_t index = 0; index < length; ++index) {
    text[cursor++] = Digits[bytes[index] >> 4];
    text[cursor++] = Digits[bytes[index] & 15];
  }
  text[cursor] = 0;
  command(text);
}

void Rak811::parseLine() {
  if (result_ == Result::Pending) {
    if (strncmp(line_, "OK", 2) == 0 && (line_[2] == 0 || line_[2] == ' ')) {
      if (line_[2] == ' ') Serial.printf("WisNode UART < %s\r\n", line_);
      result_ = Result::Ok;
      return;
    }
    if (strncmp(line_, "ERROR", 5) == 0) {
      result_ = Result::Failed;
      Serial.printf("RAK811: %s\r\n", line_);
      return;
    }
  }

  int rssi, snr, offset = 0;
  unsigned length;
  if (sscanf(line_, "at+recv=%d,%d,%u:%n", &rssi, &snr, &length, &offset) != 3 ||
      !offset || !length || length > MaxPayload || strlen(line_ + offset) != 2 * length ||
      rssi < -160 || rssi >= 0 || snr < -40 || snr > 30) {
    return;
  }
  uint8_t decoded[MaxPayload];
  for (size_t index = 0; index < length; ++index) {
    const int high = hexDigit(line_[offset + 2 * index]);
    const int low = hexDigit(line_[offset + 2 * index + 1]);
    if (high < 0 || low < 0) return;
    decoded[index] = (high << 4) | low;
  }
  memcpy(payload_, decoded, length);
  payloadLength_ = length;
  rssi_ = rssi;
  snr_ = snr;
}

void Rak811::poll() {
  while (uart_.available()) {
    const char ch = uart_.read();
    if (ch == '\r' || ch == '\n') {
      if (used_ && !overflow_) {
        line_[used_] = 0;
        parseLine();
      }
      used_ = 0;
      overflow_ = false;
    } else if (used_ < sizeof(line_) - 1) {
      line_[used_++] = ch;
    } else {
      overflow_ = true;
    }
  }
  if (result_ == Result::Pending && millis() - commandAt_ >= 600) {
    result_ = Result::Failed;
    Serial.println("RAK811: UART command timed out");
  }
}

size_t Rak811::take(void* payload, size_t capacity, int& rssi, int& snr) {
  const size_t received = payloadLength_;
  payloadLength_ = 0;
  if (!received || received > capacity) return 0;
  memcpy(payload, payload_, received);
  rssi = rssi_;
  snr = snr_;
  return received;
}

}  // namespace gh

#endif
