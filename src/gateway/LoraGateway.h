#pragma once

#ifdef GREENHOUSE_LORA_GATEWAY

#include "GreenhouseLora.h"
#include "HeaterLora.h"
#ifdef GREENHOUSE_T190
#include "Sx1262Radio.h"
#endif
#include <WebServer.h>

class History;

namespace gh {

class LoraGateway {
 public:
  void begin(History& history, uint32_t gatewaySession);
  bool poll();
  bool heard() const { return lastPacket_.sequence != 0; }
  bool online() const {
    return heard() && millis() - lastPacketAt_ < (lastProbeSequence_ ? 3 * LoraProbeIntervalMs : LoraLinkTimeoutMs);
  }
  bool reportOnline() const { return last_.sequence && millis() - lastReportAt_ < LoraLinkTimeoutMs; }
  const LoraReport& latest() const { return last_; }
  unsigned heaterOutputs() const { return heaterLinkOnline() ? heaterOutputs_ : 0; }
  void sendStatus(WebServer& web) const;
  void showHeaters(WebServer& web, const String& csrf) const;
  void heaterStatus(WebServer& web) const;
  void saveHeaters(WebServer& web);
  void switchHeater(WebServer& web);

 private:
  enum class State { Configure, SetReceiver, Listen, WaitToReply, SetSender, Reply, Turnaround };
  void configure();
  void receiveMode();
  bool receivePacket();
  bool receiveHeaterProbe(HeaterPacket& packet, int rssi, int snr);
  bool logHeaterEvent(const HeaterPacket& packet, int rssi);
  bool acceptHeaterStatus(const HeaterPacket& packet);
  void sendHeaterReply();
  bool heaterLinkOnline() const;
  bool authorizeHeaterJob(WebServer& web) const;
  void queueHeaterJob(WebServer& web, uint8_t action, const HeaterConfig* settings = nullptr);
  void finishHeaterJob(HeaterProgress progress);

#ifdef GREENHOUSE_T190
  using Radio = Sx1262Radio;
  Radio radio_;
#else
  using Radio = Rak811;
  Radio radio_{Serial2};
#endif
  State state_ = State::Configure;
  LoraReport last_{};
  LoraAck lastPacket_{};
  uint32_t lastPacketAt_ = 0;
  uint32_t lastProbeSequence_ = 0;
  uint32_t probesReceived_ = 0;
  uint32_t lastReportAt_ = 0;
  uint32_t stateAt_ = 0;
  uint32_t received_ = 0;
  uint32_t repliesSent_ = 0;
  uint32_t replyErrors_ = 0;
  int uplinkRssi_ = 0;
  int uplinkSnr_ = 0;
  bool heaterReply_ = false;
  bool eventReply_ = false;
  uint32_t eventToAck_ = 0;
  uint32_t loggedEventSession_ = 0;
  uint32_t loggedEventId_ = 0;
  uint32_t gatewaySession_ = 0;
  History* history_ = nullptr;
  bool heaterIntervalSupported_ = false;
  uint8_t heaterOutputs_ = 0;
  bool heaterAccepted_ = false;
  uint32_t heaterSession_ = 0;
  uint32_t heaterStatusAt_ = 0;
  uint32_t heaterJobAt_ = 0;
  uint32_t heaterJobId_ = 0;
  uint32_t nextHeaterJob_ = 0;
  uint16_t heaterRevision_ = 0;
  uint16_t requestedHeaterRevision_ = 0;
  HeaterConfig heaterConfig_{};
  HeaterWireConfig requestedHeaterConfig_{};
  static constexpr unsigned HouseJobCapacity = 4;
  HeaterJob heaterJobs_[HouseJobCapacity]{};
};

}  // namespace gh

#endif
