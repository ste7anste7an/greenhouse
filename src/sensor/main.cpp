#include <Arduino.h>
#include <DallasTemperature.h>
#include <OneWire.h>
#include <WiFi.h>
#include <esp_sleep.h>
#include <esp_wifi.h>
#include <mbedtls/platform_util.h>

#include "PairingSetup.h"
#include "SecureRadio.h"
#include "SetupPortal.h"

namespace {

constexpr uint8_t ProbePin = 14;  // LMS-ESP32 DS18B20 data
constexpr uint8_t SetupButton = 0;  // BOOT button, sampled after reset
constexpr uint8_t BacklogSize = 24;
constexpr uint32_t ChannelSearchPeriod = 300;
constexpr uint16_t StartupRetryInterval = 20;
constexpr uint8_t StartupRetries = 2;
constexpr uint32_t SetupButtonHoldMs = 250;

struct BufferedReading {
  gh::Data data;
  uint32_t sampledAt;
};

struct SensorState {
  uint32_t session;
  uint32_t nextSearchAt;
  uint16_t sequence;
  uint16_t interval;
  uint8_t channel;
  uint8_t first;
  uint8_t count;
  uint8_t startupRetries;
  BufferedReading backlog[BacklogSize];
};

RTC_DATA_ATTR SensorState state{};
OneWire oneWire(ProbePin);
DallasTemperature probe(&oneWire);
RadioSettings radioSettings;
SecureRadio radio;

bool connectOnChannel(uint8_t channel) {
  if (esp_wifi_set_channel(channel, WIFI_SECOND_CHAN_NONE) != ESP_OK ||
      !radio.probe() || !radio.reset()) {
    return false;
  }
  const uint32_t started = millis();
  while (millis() - started < 2700) {
    const int result = radio.handshake();
    if (result == 0) {
      return true;
    }
    if (!SecureRadio::waiting(result)) {
      Serial.printf("DTLS handshake failed: -0x%x\n", -result);
      return false;
    }
    delay(2);
  }
  return false;
}

uint8_t findGateway(uint32_t now) {
  if (connectOnChannel(state.channel)) {
    return state.channel;
  }
  if (state.nextSearchAt != 0 && now < state.nextSearchAt) {
    return 0;
  }
  state.nextSearchAt = now + ChannelSearchPeriod;
  for (uint8_t channel = 1; channel <= gh::LastChannel; ++channel) {
    if (channel != state.channel && connectOnChannel(channel)) {
      return channel;
    }
  }
  return 0;
}

bool sendReading(const gh::Data& data) {
  for (unsigned attempt = 0; attempt < 3; ++attempt) {
    const int written = radio.write(&data, sizeof(data));
    if (written != sizeof(data) && !SecureRadio::waiting(written)) {
      return false;
    }
    const uint32_t started = millis();
    while (millis() - started < 420) {
      uint8_t bytes[sizeof(gh::Ack) + 1];
      const int length = radio.read(bytes, sizeof(bytes));
      if (length == sizeof(gh::Ack)) {
        gh::Ack reply;
        memcpy(&reply, bytes, sizeof(reply));
        if (gh::validHeader(reply.header, gh::AckType) &&
            reply.header.sequence == data.header.sequence &&
            reply.header.session == data.header.session &&
            reply.channel >= 1 && reply.channel <= gh::LastChannel) {
          // A nearby gateway can be heard one channel away. Trust the channel
          // reported in its authenticated ACK and use it on the next wake.
          state.channel = reply.channel;
          if (data.ageSeconds == 0) {
            radioSettings.rememberChannel(state.channel);
          }
          state.nextSearchAt = 0;
          if (gh::validInterval(reply.intervalSeconds)) {
            state.interval = reply.intervalSeconds;
          }
          const int8_t sensorRssi = radio.rssi();
          if (data.ageSeconds == 0 && gh::validRssi(sensorRssi)) {
            gh::LinkSignal signal{data.header, sensorRssi};
            signal.header.type = gh::SignalType;
            radio.write(&signal, sizeof(signal));
          }
          return true;
        }
      } else if (length <= 0 && !SecureRadio::waiting(length)) {
        return false;
      }
      delay(2);
    }
  }
  return false;
}

void storeReading(const gh::Data& data, uint32_t now) {
  if (state.count == BacklogSize) {
    state.first = (state.first + 1) % BacklogSize;
    --state.count;
  }
  state.backlog[(state.first + state.count) % BacklogSize] = {data, now};
  ++state.count;
}

void sendBacklog(uint32_t now) {
  while (state.count != 0) {
    const BufferedReading& entry = state.backlog[state.first];
    gh::Data data = entry.data;
    data.ageSeconds = now > entry.sampledAt ? now - entry.sampledAt : 1;
    if (state.count > 1) {
      data.flags |= gh::MoreBacklog;
    } else {
      data.flags &= ~gh::MoreBacklog;
    }
    if (!sendReading(data)) {
      return;
    }
    state.first = (state.first + 1) % BacklogSize;
    --state.count;
  }
}

bool deliverTo(const Pairing& pairing, const gh::Data& data, uint32_t now) {
  if (!radio.begin(pairing, false)) {
    return false;
  }
  const uint8_t channel = findGateway(now);
  const bool delivered = channel && sendReading(data);
  if (delivered) {
    sendBacklog(now);
  }
  if (channel) {
    radio.close();
  }
  radio.end();
  return delivered;
}

int16_t readProbe() {
  probe.begin();
  DeviceAddress address;
  if (!probe.getAddress(address, 0) || address[0] != 0x28) {
    return gh::InvalidTemperature;
  }
  probe.setResolution(address, 11);
  probe.setWaitForConversion(true);
  if (!probe.requestTemperaturesByAddress(address)) {
    return gh::InvalidTemperature;
  }
  const float temperature = probe.getTempC(address);
  return temperature >= -55.0f && temperature <= 125.0f
             ? static_cast<int16_t>(lroundf(temperature * 100))
             : gh::InvalidTemperature;
}

}  // namespace

void setup() {
  const auto wakeCause = esp_sleep_get_wakeup_cause();
  const bool cold = wakeCause == ESP_SLEEP_WAKEUP_UNDEFINED || state.channel == 0;
  if (cold) {
    state = {};
    state.session = esp_random();
    state.startupRetries = StartupRetries;
  }

  Serial.begin(115200);
  radioSettings.begin("Sensor");
  if (cold) {
    state.channel = radioSettings.lastChannel();
    pinMode(SetupButton, INPUT_PULLUP);
    bool setup = false;
    bool released = false;
    uint32_t pressedAt = 0;
    const uint32_t started = millis();
    while (millis() - started < 3500 && !radioSettings.pollSerial()) {
      if (digitalRead(SetupButton) == HIGH) {
        released = true;
        pressedAt = 0;
      } else if (released && !setup) {
        const uint32_t now = millis();
        if (pressedAt == 0) {
          pressedAt = now;
        }
        setup = now - pressedAt >= SetupButtonHoldMs;
      }
      delay(5);
    }
    char code[MaxPairingCodeLength + 1]{};
    if (radioSettings.takePairingCode(code)) {
      const uint8_t channel = pairSensor(radio, radioSettings, code, state.channel);
      mbedtls_platform_zeroize(code, sizeof(code));
      Serial.println(channel ? "Sensor pairing confirmed" : "Sensor pairing failed");
      if (channel) {
        state.channel = channel;
      }
    } else if (setup || radioSettings.setupRequested() || (!radioSettings.paired() && !radioSettings.stagedPairing())) {
      runSensorSetup(radioSettings, radio, state.channel);
    }
    state.interval = radioSettings.interval();
  }
  if (!gh::validInterval(state.interval)) {
    state.interval = radioSettings.interval();
  }
  const uint64_t wakeStarted = esp_timer_get_time();

  // The ESP32's system clock advances using its RTC during deep sleep.
  const uint32_t now = static_cast<uint32_t>(time(nullptr));
  gh::Data data{};
  data.header = {gh::Magic, gh::Version, gh::DataType, gh::Node, state.sequence++, state.session};
  data.probe = readProbe();
  data.flags = (gh::validTemperature(data.probe) ? gh::ProbeOk : 0) |
               (cold ? gh::ColdBoot : 0) | (state.count ? gh::MoreBacklog : 0);

  const bool pairedHere = radioSettings.paired() || radioSettings.stagedPairing();
  bool delivered = false;
  if (pairedHere) {
    WiFi.persistent(false);
    if (WiFi.mode(WIFI_STA)) {
      esp_wifi_set_country_code("NL", false);
      esp_wifi_set_ps(WIFI_PS_NONE);
      if (const Pairing* pending = radioSettings.stagedPairing()) {
        const uint32_t searchTime = state.nextSearchAt;
        state.nextSearchAt = 0;
        delivered = deliverTo(*pending, data, now);
        if (delivered) {
          radioSettings.setPairing(*pending);
        } else {
          state.nextSearchAt = searchTime;
        }
      }
      if (!delivered && radioSettings.paired()) {
        delivered = deliverTo(radioSettings.pairing(), data, now);
        if (delivered) {
          radioSettings.clearStagedPairing();
        }
      }
      WiFi.mode(WIFI_OFF);
    }
    if (!delivered) {
      storeReading(data, now);
    }
  }

  const char* status = delivered ? "Sent" : (pairedHere ? "Offline" : "Unpaired");
  Serial.printf("Probe %.2f C, %s, channel %u, %u queued\n",
                data.probe / 100.0, status, state.channel, state.count);
  Serial.printf("Sample interval: %u s\n", state.interval);
  uint16_t sleepInterval = state.interval;
  if (delivered) {
    state.startupRetries = 0;
  } else if (pairedHere && state.startupRetries > 0) {
    --state.startupRetries;
    state.nextSearchAt = 0;
    sleepInterval = min(state.interval, StartupRetryInterval);
  }
  const uint64_t intervalUs = static_cast<uint64_t>(sleepInterval) * 1000000;
  const uint64_t awakeUs = esp_timer_get_time() - wakeStarted;
  esp_sleep_enable_timer_wakeup(intervalUs > awakeUs ? intervalUs - awakeUs : 1000000);
  esp_deep_sleep_start();
}

void loop() {}
