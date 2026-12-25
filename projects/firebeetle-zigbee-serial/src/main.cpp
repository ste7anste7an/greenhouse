#include <Arduino.h>
#include <Zigbee.h>
#include <atomic>
#include <cmath>
#include "ZigbeeUart.h"

#ifndef ZIGBEE_MODE_ZCZR
#error Select Zigbee coordinator/router mode.
#endif

namespace {

constexpr uint8_t ThermostatEndpoint = 1;
constexpr uint8_t PairingSeconds = 120;
constexpr uint8_t BootButton = 9;
constexpr uint8_t BridgeTx = 16;
constexpr uint8_t BridgeRx = 17;
constexpr size_t ReportCapacity = 16;
ZigbeeThermostat thermostat(ThermostatEndpoint);

enum class Measurement : uint8_t { Temperature, Humidity };

struct Report {
  Measurement measurement;
  float value;
  uint32_t uptime;
  uint8_t endpoint;
  esp_zb_zcl_addr_t address;
};

QueueHandle_t reports;
std::atomic<unsigned> droppedReports{0};
bool ready;
uint32_t lastHeartbeat;

void sendBridgeReport(gh::ZigbeeUartKind kind, int value) {
  Serial1.printf("%s%c,%d\n", gh::ZigbeeUartPrefix, static_cast<char>(kind), value);
}

void queueReport(Measurement measurement, float value, uint8_t endpoint, esp_zb_zcl_addr_t address) {
  const Report report{measurement, value, millis(), endpoint, address};
  if (xQueueSend(reports, &report, 0) != pdTRUE) {
    ++droppedReports;
  }
}

void receiveTemperature(float value, uint8_t endpoint, esp_zb_zcl_addr_t address) {
  if (value >= -273.15f && value <= 327.67f) {
    queueReport(Measurement::Temperature, value, endpoint, address);
  }
}

void receiveHumidity(float value, uint8_t endpoint, esp_zb_zcl_addr_t address) {
  if (value >= 0.0f && value <= 100.0f) {
    queueReport(Measurement::Humidity, value, endpoint, address);
  }
}

void printReport(const Report& report) {
  const bool temperature = report.measurement == Measurement::Temperature;
  const char* source = "unknown";
  if (report.address.addr_type == ESP_ZB_ZCL_ADDR_TYPE_IEEE) {
    source = ZigbeeCore::formatIEEEAddress(report.address.u.ieee_addr);
  } else if (report.address.addr_type == ESP_ZB_ZCL_ADDR_TYPE_SHORT) {
    source = ZigbeeCore::formatShortAddress(report.address.u.short_addr);
  }
  Serial.printf("{\"type\":\"%s\",\"value\":%.2f,\"unit\":\"%s\",\"source\":\"%s\","
                "\"endpoint\":%u,\"uptime_ms\":%lu}\n",
                temperature ? "temperature" : "humidity", report.value, temperature ? "C" : "%RH",
                source, report.endpoint, static_cast<unsigned long>(report.uptime));
  sendBridgeReport(temperature ? gh::ZigbeeUartKind::Temperature : gh::ZigbeeUartKind::Humidity,
                   static_cast<int>(lroundf(report.value * 100)));
}

void printHelp() {
  Serial.println("# Commands: pair, close, read, status, help");
  Serial.println("# Press BOOT after startup to open a 120-second pairing window.");
}

void pairSensor() {
  if (!ready) {
    Serial.println("# Zigbee coordinator unavailable.");
    return;
  }
  Zigbee.openNetwork(PairingSeconds);
  Serial.println("# Pairing requested for 120 seconds. Put the thermometer in pairing mode.");
}

void handleCommand(const char* command) {
  if (strcasecmp(command, "help") == 0) {
    printHelp();
  } else if (strcasecmp(command, "status") == 0) {
    Serial.printf("# Coordinator %s, thermometer %s\n", ready ? "ready" : "unavailable",
                  ready && thermostat.bound() ? "bound" : "unbound");
  } else if (strcasecmp(command, "pair") == 0) {
    pairSensor();
  } else if (!ready) {
    Serial.println("# Zigbee coordinator unavailable.");
  } else if (strcasecmp(command, "close") == 0) {
    Zigbee.closeNetwork();
    Serial.println("# Pairing closed.");
  } else if (strcasecmp(command, "read") == 0) {
    if (thermostat.bound()) {
      thermostat.getTemperature();
      thermostat.getHumidity();
      Serial.println("# Read requested. A battery thermometer may need to wake up.");
    } else {
      Serial.println("# No thermometer bound. Run pair first.");
    }
  } else {
    Serial.println("# Unknown command. Run help for the command list.");
  }
}

void serviceSerial() {
  static char command[32];
  static size_t length;
  static bool overflow;
  while (Serial.available()) {
    const int ch = Serial.read();
    if (ch == '\r' || ch == '\n') {
      if (overflow) {
        Serial.println("# Command too long.");
      } else if (length) {
        command[length] = '\0';
        handleCommand(command);
      }
      length = 0;
      overflow = false;
    } else if (ch == '\b' || ch == 127) {
      if (length && !overflow) {
        --length;
      }
    } else if (ch >= ' ' && ch <= '~' && !overflow) {
      if (length < sizeof(command) - 1) {
        command[length++] = static_cast<char>(ch);
      } else {
        overflow = true;
      }
    }
  }
}

void serviceBootButton() {
  static bool lastPressed;
  static bool previousState;
  static uint32_t changedAt;
  const bool pressed = digitalRead(BootButton) == LOW;
  const uint32_t now = millis();
  if (pressed != previousState) {
    previousState = pressed;
    changedAt = now;
  }
  if (pressed != lastPressed && now - changedAt >= 35) {
    lastPressed = pressed;
    if (pressed) {
      pairSensor();
    }
  }
}

}  // namespace

void setup() {
  Serial.begin(115200);
  Serial1.begin(gh::ZigbeeUartBaud, SERIAL_8N1, BridgeRx, BridgeTx);
  pinMode(BootButton, INPUT_PULLUP);
  reports = xQueueCreate(ReportCapacity, sizeof(Report));
  if (!reports) {
    Serial.println("# Could not allocate the Zigbee report queue.");
    return;
  }

  thermostat.setManufacturerAndModel("Greenhouse", "Zigbee Serial");
  thermostat.onTempReceiveWithSource(receiveTemperature);
  thermostat.onHumidityReceiveWithSource(receiveHumidity);
  Zigbee.setRebootOpenNetwork(0);
  ready = Zigbee.addEndpoint(&thermostat) && Zigbee.begin(ZIGBEE_COORDINATOR);
  if (ready) {
    Zigbee.closeNetwork();
    sendBridgeReport(gh::ZigbeeUartKind::Heartbeat, 0);
    lastHeartbeat = millis();
  }
  Serial.println(ready ? "# FireBeetle Zigbee coordinator ready." : "# Zigbee coordinator failed to start.");
  printHelp();
}

void loop() {
  serviceSerial();
  serviceBootButton();
  if (ready && millis() - lastHeartbeat >= gh::ZigbeeUartHeartbeatMs) {
    sendBridgeReport(gh::ZigbeeUartKind::Heartbeat, 0);
    lastHeartbeat = millis();
  }
  Report report;
  while (reports && xQueueReceive(reports, &report, 0) == pdTRUE) {
    printReport(report);
  }
  const unsigned dropped = droppedReports.exchange(0);
  if (dropped) {
    Serial.printf("# Dropped %u reports while serial output was busy.\n", dropped);
  }
  delay(5);
}
