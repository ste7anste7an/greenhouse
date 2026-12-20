#include "RadioSettings.h"
#include "WebLogin.h"

#include <mbedtls/platform_util.h>

namespace {

constexpr uint8_t EmptyPeer[6]{};

bool validPeer(const uint8_t* peer, const uint8_t* local) {
  return !(peer[0] & 1) && memcmp(peer, EmptyPeer, 6) != 0 && memcmp(peer, local, 6) != 0;
}

int hexDigit(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  c |= 32;
  return c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

bool readHex(const char* text, uint8_t* bytes, size_t count) {
  if (strlen(text) != count * 2) {
    return false;
  }
  for (size_t index = 0; index < count; ++index) {
    const int high = hexDigit(text[index * 2]);
    const int low = hexDigit(text[index * 2 + 1]);
    if (high < 0 || low < 0) {
      return false;
    }
    bytes[index] = (high << 4) | low;
  }
  return true;
}

}  // namespace

void RadioSettings::begin(const char* role, const char* partition) {
  esp_read_mac(localMac_, ESP_MAC_WIFI_STA);
  Serial.printf("%s STA MAC %02X:%02X:%02X:%02X:%02X:%02X\n", role, localMac_[0], localMac_[1],
                localMac_[2], localMac_[3], localMac_[4], localMac_[5]);
  stored_ = storage_.begin("ghradio", false, partition);
  if (stored_) {
    paired_ = storage_.getBytesLength("pair") == sizeof(pairing_) &&
              storage_.getBytes("pair", &pairing_, sizeof(pairing_)) == sizeof(pairing_) &&
              (memcmp(pairing_.peer, EmptyPeer, sizeof(EmptyPeer)) == 0 ||
               validPeer(pairing_.peer, localMac_));
    staged_ = storage_.getBytesLength("pending") == sizeof(stagedPairing_) &&
              storage_.getBytes("pending", &stagedPairing_, sizeof(stagedPairing_)) == sizeof(stagedPairing_) &&
              validPeer(stagedPairing_.peer, localMac_);
    const uint16_t saved = storage_.getUShort("interval", gh::Interval);
    if (gh::validInterval(saved)) {
      interval_ = saved;
    }
  } else {
    Serial.println("Radio settings storage unavailable");
  }
}

bool RadioSettings::parseInterval(const char* value, uint16_t& seconds) {
  if (!value || !*value || strspn(value, "0123456789") != strlen(value)) {
    return false;
  }
  const unsigned long parsed = strtoul(value, nullptr, 10);
  if (!gh::validInterval(parsed)) {
    return false;
  }
  seconds = parsed;
  return true;
}

bool RadioSettings::setInterval(uint16_t seconds) {
  if (!stored_ || !gh::validInterval(seconds) ||
      storage_.putUShort("interval", seconds) != sizeof(seconds)) {
    return false;
  }
  interval_ = seconds;
  return true;
}

bool RadioSettings::setPassword(const char* hex) {
  Pairing updated{};
  const bool saved = hex && readHex(hex, updated.secret, sizeof(updated.secret)) && setPairing(updated);
  mbedtls_platform_zeroize(&updated, sizeof(updated));
  return saved;
}

bool RadioSettings::setPairing(const Pairing& pairing) {
  if (!stored_ || storage_.putBytes("pair", &pairing, sizeof(pairing)) != sizeof(pairing)) {
    return false;
  }
  pairing_ = pairing;
  paired_ = true;
  clearStagedPairing();
  return true;
}

bool RadioSettings::stagePairing(const Pairing& pairing) {
  if (!stored_ || !validPeer(pairing.peer, localMac_) ||
      storage_.putBytes("pending", &pairing, sizeof(pairing)) != sizeof(pairing)) {
    return false;
  }
  stagedPairing_ = pairing;
  staged_ = true;
  return true;
}

void RadioSettings::clearStagedPairing() {
  if (staged_ && storage_.remove("pending")) {
    mbedtls_platform_zeroize(&stagedPairing_, sizeof(stagedPairing_));
    staged_ = false;
  }
}

bool RadioSettings::validPairingCode(const char* value) {
  const size_t length = value ? strlen(value) : 0;
  if (length < MinPairingCodeLength || length > MaxPairingCodeLength) {
    return false;
  }
  for (size_t index = 0; index < length; ++index) {
    if (value[index] < ' ' || value[index] > '~') {
      return false;
    }
  }
  return true;
}

bool RadioSettings::takePairingCode(char (&code)[MaxPairingCodeLength + 1]) {
  if (!pairingCode_[0]) {
    return false;
  }
  memcpy(code, pairingCode_, sizeof(code));
  mbedtls_platform_zeroize(pairingCode_, sizeof(pairingCode_));
  return true;
}

String RadioSettings::webPassword() {
  return storage_.getString(gh::WebPasswordKey, gh::DefaultSetupLogin);
}

bool RadioSettings::setWebPassword(const String& password) {
  return stored_ && storage_.putString(gh::WebPasswordKey, password) == password.length();
}

uint8_t RadioSettings::lastChannel() {
  const uint8_t channel = stored_ ? storage_.getUChar("channel", gh::DefaultChannel) : gh::DefaultChannel;
  return channel >= 1 && channel <= gh::LastChannel ? channel : gh::DefaultChannel;
}

void RadioSettings::rememberChannel(uint8_t channel) {
  if (stored_ && channel != lastChannel()) {
    storage_.putUChar("channel", channel);
  }
}

bool RadioSettings::command() {
  if (strncmp(line_, "CODE ", 5) == 0) {
    const char* code = line_ + 5;
    const bool valid = validPairingCode(code);
    if (valid) {
      strlcpy(pairingCode_, code, sizeof(pairingCode_));
    }
    Serial.println(valid ? "Setup code accepted" : "Setup code rejected");
    return false;
  }
  char* next = nullptr;
  const char* op = strtok_r(line_, " ", &next);
  if (!op) {
    return false;
  }
  if (strcmp(op, "STATUS") == 0) {
    Serial.printf("Radio configured: %s, interval: %u s\n", paired_ ? "yes" : "no", interval_);
    return false;
  }
  if (strcmp(op, "INTERVAL") == 0) {
    uint16_t seconds;
    if (parseInterval(strtok_r(nullptr, " ", &next), seconds) && !strtok_r(nullptr, " ", &next) &&
        setInterval(seconds)) {
      Serial.println("Interval saved");
    } else {
      Serial.println("Interval rejected; enter 10 through 3600 seconds");
    }
    return false;
  }
  if (strcmp(op, "PASSWORD") == 0) {
    const char* secret = strtok_r(nullptr, " ", &next);
    const bool saved = secret && !strtok_r(nullptr, " ", &next) && setPassword(secret);
    Serial.println(saved ? "Pairing saved" : "Pairing rejected");
    return saved;
  }
  if (strcmp(op, "APKEY") == 0) {
    const char* password = strtok_r(nullptr, " ", &next);
    const size_t length = password ? strlen(password) : 0;
    const bool saved = stored_ && length >= 12 && length <= 63 &&
                       !strtok_r(nullptr, " ", &next) && storage_.putString("setup", password) == length;
    Serial.println(saved ? "Setup password saved" : "Setup password rejected");
    return false;
  }
  if (strcmp(op, "SETUP") == 0) {
    setupRequested_ = true;
    return false;
  }
  if (strcmp(op, "PAIR") == 0) {
    const char* peer = strtok_r(nullptr, " ", &next);
    const char* secret = strtok_r(nullptr, " ", &next);
    Pairing updated{};
    const bool saved = stored_ && peer && secret && !strtok_r(nullptr, " ", &next) &&
                       readHex(peer, updated.peer, sizeof(updated.peer)) &&
                       validPeer(updated.peer, localMac_) &&
                       readHex(secret, updated.secret, sizeof(updated.secret)) &&
                       setPairing(updated);
    mbedtls_platform_zeroize(&updated, sizeof(updated));
    Serial.println(saved ? "Pairing saved" : "Pairing rejected");
    return saved;
  }
  Serial.println("Commands: STATUS, INTERVAL <seconds>, CODE <setup password>, PASSWORD <secret-hex>");
  return false;
}

bool RadioSettings::pollSerial() {
  while (Serial.available()) {
    const int ch = Serial.read();
    if (ch == '\r' || ch == '\n') {
      line_[used_] = '\0';
      const bool changed = !overflow_ && command();
      mbedtls_platform_zeroize(line_, sizeof(line_));
      used_ = 0;
      overflow_ = false;
      if (changed) {
        return true;
      }
    } else if (ch >= 32 && ch <= 126 && used_ < sizeof(line_) - 1) {
      line_[used_++] = static_cast<char>(ch);
    } else {
      overflow_ = true;
    }
  }
  return false;
}
