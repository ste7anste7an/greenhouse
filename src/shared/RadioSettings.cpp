#include "RadioSettings.h"
#include "WebLogin.h"

#if __has_include(<esp_mac.h>)
#include <esp_mac.h>
#endif
#include <mbedtls/platform_util.h>

namespace {

constexpr uint8_t EmptyPeer[6]{};
constexpr char SensorResetKey[] = "sensorReset";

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

bool hasSensitiveSerialArguments(const char* line) {
  line += strspn(line, " ");
  return strncmp(line, "CODE ", 5) == 0 || strncmp(line, "PASSWORD ", 9) == 0 ||
         strncmp(line, "APKEY ", 6) == 0 || strncmp(line, "APSETUP ", 8) == 0 ||
         strncmp(line, "PAIR ", 5) == 0;
}

}  // namespace

void RadioSettings::begin(const char* role, const char* partition) {
  esp_read_mac(localMac_, ESP_MAC_WIFI_STA);
  Serial.printf("%s STA MAC %02X:%02X:%02X:%02X:%02X:%02X\r\n", role, localMac_[0], localMac_[1],
                localMac_[2], localMac_[3], localMac_[4], localMac_[5]);
  stored_ = storage_.begin("ghradio", false, partition);
  if (stored_) {
    if (storage_.getType("setupQr") == PT_BLOB && storage_.getBytesLength("setupQr") == sizeof(setupWifi_) &&
        (storage_.getBytes("setupQr", &setupWifi_, sizeof(setupWifi_)) != sizeof(setupWifi_) ||
         !gh::validSetupWifi(setupWifi_))) {
      setupWifi_ = {};
    }
    if (storage_.isKey(SensorResetKey)) {
      if (!resetToDefaults()) {
        setupRequested_ = true;
        Serial.println("Could not complete the radio settings reset");
      }
      return;
    }
    paired_ = storage_.getType("pair") == PT_BLOB &&
              storage_.getBytesLength("pair") == sizeof(pairing_) &&
              storage_.getBytes("pair", &pairing_, sizeof(pairing_)) == sizeof(pairing_) &&
              (memcmp(pairing_.peer, EmptyPeer, sizeof(EmptyPeer)) == 0 ||
               validPeer(pairing_.peer, localMac_));
    staged_ = storage_.getType("pending") == PT_BLOB &&
              storage_.getBytesLength("pending") == sizeof(stagedPairing_) &&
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

bool RadioSettings::resetToDefaults() {
  if (!stored_ || (!storage_.isKey(SensorResetKey) && !storage_.putBool(SensorResetKey, true))) {
    return false;
  }
  mbedtls_platform_zeroize(&pairing_, sizeof(pairing_));
  mbedtls_platform_zeroize(&stagedPairing_, sizeof(stagedPairing_));
  mbedtls_platform_zeroize(pairingCode_, sizeof(pairingCode_));
  mbedtls_platform_zeroize(&setupWifi_, sizeof(setupWifi_));
  paired_ = false;
  staged_ = false;
  interval_ = gh::Interval;
  setupRequested_ = true;
  constexpr const char* keys[] = {"pair", "pending", "interval", "channel", "setupQr", "setup", gh::WebPasswordKey};
  for (const char* key : keys) {
    if (storage_.isKey(key) && !storage_.remove(key)) {
      return false;
    }
  }
  return storage_.remove(SensorResetKey);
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

String RadioSettings::setupPassword() {
  if (gh::validSetupWifi(setupWifi_)) {
    return setupWifi_.key;
  }
  const String password = stored_ ? storage_.getString("setup", "") : String();
  return password.length() >= gh::SetupWifiMinPasswordLength && password.length() <= 63
         ? password : String(gh::DefaultSetupWifiPassword);
}

bool RadioSettings::setSetupWifi(const gh::SetupWifi& wifi) {
  if (!stored_ || !gh::validSetupWifi(wifi)) {
    return false;
  }
  if (memcmp(&setupWifi_, &wifi, sizeof(wifi)) == 0) {
    return true;
  }
  if (storage_.putBytes("setupQr", &wifi, sizeof(wifi)) != sizeof(wifi)) {
    return false;
  }
  setupWifi_ = wifi;
  Serial.println("Shared setup Wi-Fi saved");
  return true;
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
    Serial.printf("Radio configured: %s, interval: %u s\r\n", paired_ ? "yes" : "no", interval_);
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
  if (strcmp(op, "APSETUP") == 0) {
    const char* ssid = strtok_r(nullptr, " ", &next);
    const char* key = next;
    gh::SetupWifi wifi{};
    const bool saved = ssid && key && strlen(ssid) == sizeof(wifi.ssid) - 1 &&
                       gh::validSetupWifiPassword(key);
    if (saved) {
      strlcpy(wifi.ssid, ssid, sizeof(wifi.ssid));
      strlcpy(wifi.key, key, sizeof(wifi.key));
    }
    const bool updated = saved && setSetupWifi(wifi);
    Serial.println(updated ? "Setup profile saved" : "Setup profile rejected");
    mbedtls_platform_zeroize(&wifi, sizeof(wifi));
    return updated;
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

bool RadioSettings::pollSerial(bool (*handleCommand)(const char*), bool echo) {
  while (Serial.available()) {
    const int ch = Serial.read();
    if (echo) {
      const bool followsCarriageReturn = serialCarriageReturn_;
      serialCarriageReturn_ = ch == '\r';
      if (ch == '\n' && followsCarriageReturn) {
        continue;
      }
    }
    if (ch == '\r' || ch == '\n') {
      if (echo) {
        Serial.println();
      }
      line_[used_] = '\0';
      const bool changed = !overflow_ && (!handleCommand || !handleCommand(line_)) && command();
      mbedtls_platform_zeroize(line_, sizeof(line_));
      used_ = 0;
      overflow_ = false;
      if (changed) {
        return true;
      }
    } else if (echo && (ch == '\b' || ch == 127)) {
      if (used_ && !overflow_) {
        line_[--used_] = '\0';
        Serial.print("\b \b");
      }
    } else if (ch >= 32 && ch <= 126 && used_ < sizeof(line_) - 1) {
      line_[used_++] = static_cast<char>(ch);
      if (echo) {
        line_[used_] = '\0';
        Serial.write(ch != ' ' && hasSensitiveSerialArguments(line_) ? '*' : ch);
      }
    } else {
      overflow_ = true;
    }
  }
  return false;
}
