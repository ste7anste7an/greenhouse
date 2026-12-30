#if defined(GREENHOUSE_T190) || defined(GREENHOUSE_UNIT_C6L)

#include "Sx1262Radio.h"
#ifdef GREENHOUSE_UNIT_C6L
#include "UnitC6lBoard.h"
#include <M5Unified.h>
#else
#include "T190Board.h"
#endif

#include <cmath>

namespace gh {
namespace {

constexpr float FrequencyMHz = 869.525f;
constexpr float BandwidthKHz = 125.0f;
constexpr uint8_t SpreadingFactor = 7;
constexpr uint8_t CodingRateDenominator = 5;
constexpr int8_t PowerDbm = 5;
constexpr uint16_t PreambleSymbols = 8;
#ifdef GREENHOUSE_UNIT_C6L
namespace board = unitC6l;
constexpr float TcxoVolts = 3.0f;
constexpr bool UseLdo = true;
#else
namespace board = t190;
constexpr float TcxoVolts = 1.8f;
constexpr bool UseLdo = false;
#endif
constexpr uint32_t TxTimeoutMs = 500;

}  // namespace

Sx1262Radio::Sx1262Radio()
#ifdef GREENHOUSE_UNIT_C6L
    : module_(board::LoraSelect, board::LoraInterrupt, RADIOLIB_NC, board::LoraBusy, SPI),
#else
    : spi_(HSPI),
      module_(board::LoraSelect, board::LoraInterrupt, board::LoraReset, board::LoraBusy, spi_),
#endif
      radio_(&module_) {}

void Sx1262Radio::begin() {
  pinMode(board::LoraInterrupt, INPUT);
#ifdef GREENHOUSE_UNIT_C6L
  SPI.begin(board::LoraClock, board::LoraMiso, board::LoraMosi, board::LoraSelect);
#else
  spi_.begin(board::LoraClock, board::LoraMiso, board::LoraMosi, board::LoraSelect);
#endif
}

void Sx1262Radio::setResult(const char* operation, int16_t status) {
  result_ = status == RADIOLIB_ERR_NONE ? Result::Ok : Result::Failed;
  if (result_ == Result::Failed) Serial.printf("SX1262 %s failed (%d)\r\n", operation, status);
}

void Sx1262Radio::configure() {
  mode_ = Mode::Standby;
  payloadLength_ = 0;
#ifdef GREENHOUSE_UNIT_C6L
  auto& expander = M5.getIOExpander(0);
  expander.digitalWrite(board::ExpanderReset, false);
  delay(100);
  expander.digitalWrite(board::ExpanderReset, true);
  expander.digitalWrite(board::ExpanderAntenna, true);
  expander.digitalWrite(board::ExpanderLna, true);
  delay(10);
#endif
  // Match the house RAK811's LoRa P2P modulation and packed payloads.
  int16_t status = radio_.begin(FrequencyMHz, BandwidthKHz, SpreadingFactor, CodingRateDenominator,
                                RADIOLIB_SX126X_SYNC_WORD_PRIVATE, PowerDbm, PreambleSymbols,
                                TcxoVolts, UseLdo);
  if (status == RADIOLIB_ERR_NONE) status = radio_.setDio2AsRfSwitch(true);
  if (status == RADIOLIB_ERR_NONE) status = radio_.explicitHeader();
  if (status == RADIOLIB_ERR_NONE) status = radio_.setCRC(2);
  setResult("configuration", status);
  if (status == RADIOLIB_ERR_NONE) Serial.println("SX1262 ready at 869.525 MHz");
}

void Sx1262Radio::sendMode() {
  mode_ = Mode::Standby;
  payloadLength_ = 0;
  setResult("standby", radio_.standby());
}

void Sx1262Radio::receiveMode() {
  payloadLength_ = 0;
  setResult("receive setup", radio_.startReceive());
  mode_ = result_ == Result::Ok ? Mode::Receiving : Mode::Standby;
}

void Sx1262Radio::send(const void* payload, size_t length) {
  if (!length || length > MaxPayload) {
    result_ = Result::Failed;
    return;
  }
  const int16_t status = radio_.startTransmit(static_cast<const uint8_t*>(payload), length);
  if (status != RADIOLIB_ERR_NONE) {
    setResult("transmit start", status);
    return;
  }
  txStartedAt_ = millis();
  mode_ = Mode::Transmitting;
  result_ = Result::Pending;
}

void Sx1262Radio::poll() {
  if (mode_ == Mode::Transmitting) {
    if (digitalRead(board::LoraInterrupt) == HIGH) {
      const auto irq = radio_.getIrqFlags();
      const int16_t status = radio_.finishTransmit();
      mode_ = Mode::Standby;
      setResult("transmit", irq & RADIOLIB_SX126X_IRQ_TX_DONE ? status : RADIOLIB_ERR_TX_TIMEOUT);
    } else if (millis() - txStartedAt_ >= TxTimeoutMs) {
      radio_.finishTransmit();
      mode_ = Mode::Standby;
      setResult("transmit", RADIOLIB_ERR_TX_TIMEOUT);
    }
    return;
  }
  if (mode_ != Mode::Receiving || digitalRead(board::LoraInterrupt) == LOW) return;

  const size_t size = radio_.getPacketLength();
  if (size && size <= MaxPayload && !payloadLength_ &&
      radio_.readData(payload_, size) == RADIOLIB_ERR_NONE) {
    payloadLength_ = size;
    // GetPacketStatus returns packet RSSI, signed SNR, and despread signal RSSI.
    uint8_t status[3]{};
    if (module_.SPIreadStream(RADIOLIB_SX126X_CMD_GET_PACKET_STATUS, status, sizeof(status)) == RADIOLIB_ERR_NONE) {
      rssi_ = lroundf(-status[0] / 2.0f);
      snr_ = lroundf(static_cast<int8_t>(status[1]) / 4.0f);
    } else {
      rssi_ = 0;
      snr_ = 0;
    }
  }
  const int16_t status = radio_.startReceive();
  if (status != RADIOLIB_ERR_NONE) {
    mode_ = Mode::Standby;
    setResult("receive restart", status);
  }
}

size_t Sx1262Radio::take(void* payload, size_t capacity, int& rssi, int& snr) {
  const size_t size = payloadLength_;
  payloadLength_ = 0;
  if (!size || size > capacity) return 0;
  memcpy(payload, payload_, size);
  rssi = rssi_;
  snr = snr_;
  return size;
}

}  // namespace gh

#endif
