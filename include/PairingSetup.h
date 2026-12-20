#pragma once

#include "SecureRadio.h"
#include <crypto_cpace.h>

class GatewayPairing {
 public:
  bool arm(SecureRadio& radio, const char* code);
  bool service(SecureRadio& radio, RadioSettings& settings, uint8_t channel);
  const char* status() const { return status_; }

 private:
  void close(SecureRadio& radio, const char* status);

  char code_[MaxPairingCodeLength + 1]{};
  uint8_t local_[6]{};
  uint8_t attempts_ = 0;
  uint32_t opened_ = 0;
  uint32_t attemptStarted_ = 0;
  uint32_t lastReady_ = 0;
  gh::PairingFrame reply_{};
  crypto_cpace_shared_keys keys_{};
  const char* status_ = "Enter a new code to start pairing.";
};

uint8_t pairSensor(SecureRadio& radio, RadioSettings& settings, const char* code, uint8_t preferredChannel);
