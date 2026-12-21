#pragma once

#include <Arduino.h>

enum class PushKind : uint8_t { Test, Offline, BelowLimit, AboveLimit };

struct PushJob {
  char token[31];
  char user[31];
  char message[128];
  uint32_t configVersion;
  PushKind kind;
  bool active;
};

struct PushResult {
  uint32_t configVersion;
  int status;
  PushKind kind;
  bool active;
};

class Pushover {
 public:
  bool begin();
  bool send(const PushJob& job);
  bool poll(PushResult& result);
  bool ready() const { return jobs_ && results_; }

 private:
  static void worker(void* instance);
  QueueHandle_t jobs_ = nullptr;
  QueueHandle_t results_ = nullptr;
};
