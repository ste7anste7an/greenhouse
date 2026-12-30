#pragma once

#include "Greenhouse.h"

class WebServer;

namespace gh {

class HtmlResponse;

constexpr unsigned HeaterActionCount = 4;
constexpr unsigned HeaterTriggerCount = 2;
constexpr unsigned HeaterBurstCount = 3;
constexpr uint32_t HeaterBurstGapMs = 2000;
constexpr unsigned HeaterJobCapacity = 16;
constexpr uint8_t DefaultHeaterIntervalMinutes = 5;
constexpr uint8_t MaxHeaterIntervalMinutes = 60;
extern const char* const HeaterNames[HeaterActionCount];

struct HeaterCode {
  uint32_t value = 0;
  uint8_t bits = 0;
};

struct HeaterTrigger {
  int16_t temperature = InvalidTemperature;
  uint8_t falling = 0;
  uint8_t rising = 0;
};

struct HeaterConfig {
  HeaterCode codes[HeaterActionCount]{};
  HeaterTrigger triggers[HeaterTriggerCount]{};
  uint8_t intervalMinutes = DefaultHeaterIntervalMinutes;
};

enum class HeaterSource : uint8_t { Temperature, RelayPage, HousePage };

enum class HeaterProgress : uint8_t {
  None, Queued, Sending, Pausing, Sent, Saved, Failed, Cancelled,
  AwaitingRelay, RelayAccepted, Unconfirmed, Conflict, Rejected
};

struct HeaterJob {
  uint32_t id;
  HeaterProgress progress;
  uint8_t action;
  uint8_t burst;
  uint16_t revision;
};

bool validHeaterConfig(const HeaterConfig& data);
bool readHeaterForm(WebServer& web, HeaterConfig& config);
bool readHeaterAction(WebServer& web, uint8_t& action);
void sendHeaterJobAccepted(WebServer& web, uint32_t id);
void sendHeaterJobs(WebServer& web, const HeaterJob* jobs, unsigned count);
void showHeaterForms(WebServer& web, const String& csrf, const HeaterConfig& config,
                     uint32_t peerSession = 0, uint16_t peerRevision = 0, bool showInterval = true);
void showHeaterForms(HtmlResponse& page, const String& csrf, const HeaterConfig& config);

}  // namespace gh
