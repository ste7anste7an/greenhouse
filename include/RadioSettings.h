#pragma once

#include <Preferences.h>
#include "Greenhouse.h"

struct Pairing {
  uint8_t peer[6];
  uint8_t secret[32];
};

constexpr size_t MinPairingCodeLength = 6;
constexpr size_t MaxPairingCodeLength = 64;

class RadioSettings {
 public:
  void begin(const char* role, const char* partition = nullptr);
  bool pollSerial(bool (*handleCommand)(const char*) = nullptr, bool echo = false);
  bool setInterval(uint16_t seconds);
  bool setPassword(const char* hex);
  bool setPairing(const Pairing& pairing);
  bool stagePairing(const Pairing& pairing);
  void clearStagedPairing();
  bool resetToDefaults();
  bool takePairingCode(char (&code)[MaxPairingCodeLength + 1]);
  String setupPassword();
  const gh::SetupWifi& setupWifi() const { return setupWifi_; }
  bool setSetupWifi(const gh::SetupWifi& wifi);
  String webPassword();
  bool setWebPassword(const String& password);
  uint8_t lastChannel();
  void rememberChannel(uint8_t channel);
  bool setupRequested() const { return setupRequested_; }
  static bool parseInterval(const char* value, uint16_t& seconds);
  static bool validPairingCode(const char* value);
  const Pairing& pairing() const { return pairing_; }
  const Pairing* stagedPairing() const { return staged_ ? &stagedPairing_ : nullptr; }
  bool paired() const { return paired_; }
  uint16_t interval() const { return interval_; }

 private:
  bool command();

  Preferences storage_;
  Pairing pairing_{};
  Pairing stagedPairing_{};
  gh::SetupWifi setupWifi_{};
  uint8_t localMac_[6]{};
  char pairingCode_[MaxPairingCodeLength + 1]{};
  uint16_t interval_ = gh::Interval;
  bool stored_ = false;
  bool paired_ = false;
  bool staged_ = false;
  bool setupRequested_ = false;
  bool overflow_ = false;
  bool serialCarriageReturn_ = false;
  char line_[96]{};
  size_t used_ = 0;
};
