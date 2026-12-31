#ifdef GREENHOUSE_TTGO_LORA

#include "TtgoLoraDisplay.h"

#include "Greenhouse.h"
#include "TtgoDisplay.h"
#include <math.h>
#ifdef GREENHOUSE_FIRMWARE_PULL
#include "../gateway/FirmwareUpdate.h"
#endif
#ifdef GREENHOUSE_RELAY_MAINTENANCE
#include "RelayMaintenance.h"
#include "RemoteTunnel.h"
#endif

namespace {

#ifdef GREENHOUSE_T190
constexpr int RowHeight = 30;
#else
constexpr int RowHeight = 24;
#endif
#ifdef GREENHOUSE_T190_RELAY
bool showingWifiDiagnostics;
#endif
lgfx::LGFX_Sprite rowBuffer;
bool showingSetup;
uint8_t drawnRows;

uint16_t tunnelStatusColor(bool connected, bool blinkOn) {
  if (connected) return TFT_GREEN;
  return blinkOn ? TFT_YELLOW : 0;
}

enum class GraphicKind : uint8_t { None, BleBattery, HeaterStates, OtaProgress };

struct RowGraphic {
  constexpr RowGraphic(GraphicKind kind = GraphicKind::None, uint8_t value = 0, uint8_t phase = 0)
      : kind(kind), value(value), phase(phase) {}
  GraphicKind kind;
  uint8_t value;
  uint8_t phase;
};

uint8_t fanPhase(bool running) {
  constexpr uint32_t FanStepMs = 200;
  return running ? (millis() / FanStepMs) % 4 : 0;
}

void drawFan(int centerX, bool running, uint8_t phase) {
  constexpr int CenterY = RowHeight / 2;
  constexpr uint16_t MutedRing = 0x3186;
  constexpr float Pi = 3.14159265f;
  const uint16_t color = running ? TFT_GREEN : TFT_DARKGREY;
  rowBuffer.drawCircle(centerX, CenterY, 10, running ? TFT_DARKGREEN : MutedRing);
  const float rotation = running ? phase * (Pi / 6) : 0;
  for (int blade = 0; blade < 3; ++blade) {
    const float angle = rotation + blade * (2 * Pi / 3);
    const float c = cosf(angle);
    const float s = sinf(angle);
    rowBuffer.fillTriangle(centerX + lroundf(c + s), CenterY + lroundf(s - c),
                           centerX + lroundf(7 * c + 3 * s), CenterY + lroundf(7 * s - 3 * c),
                           centerX + lroundf(5 * c - 4 * s), CenterY + lroundf(5 * s + 4 * c), color);
  }
  rowBuffer.fillCircle(centerX, CenterY, 2, color);
}

void drawBleBattery(uint8_t percent) {
  constexpr int BodyWidth = 49;
  constexpr int BodyHeight = 16;
  constexpr int RightMargin = 6;
  constexpr int TerminalWidth = 3;
  const int left = rowBuffer.width() - RightMargin - TerminalWidth - BodyWidth;
  constexpr int Top = (RowHeight - BodyHeight) / 2;
  const bool known = percent <= 100;
  const uint16_t outline = known ? TFT_LIGHTGREY : TFT_DARKGREY;
  rowBuffer.drawRect(left, Top, BodyWidth, BodyHeight, outline);
  rowBuffer.fillRect(left + BodyWidth, Top + 5, TerminalWidth, 6, outline);
  rowBuffer.setTextSize(1);
  rowBuffer.setTextColor(TFT_LIGHTGREY);
  rowBuffer.drawString("BLE", left - 23, RowHeight / 2);
  if (!known) {
    rowBuffer.drawString("?", left + (BodyWidth - 6) / 2, RowHeight / 2);
    return;
  }
  const int filled = (percent + 19) / 20;
  const uint16_t color = percent <= 20 ? TFT_RED : percent <= 40 ? TFT_YELLOW : TFT_GREEN;
  for (int segment = 0; segment < 5; ++segment) {
    rowBuffer.fillRect(left + 3 + segment * 9, Top + 3, 7, BodyHeight - 6,
                       segment < filled ? color : TFT_DARKGREY);
  }
}

void drawHeaterStates(uint8_t outputs, uint8_t phase) {
  constexpr int GroupWidth = 48;
  constexpr int Gap = 5;
  const int left = rowBuffer.width() - 6 - 2 * GroupWidth - Gap;
  rowBuffer.setTextSize(1.25f);
  for (unsigned heater = 0; heater < 2; ++heater) {
    const uint8_t bit = 1U << heater;
    const bool known = outputs & (bit << 2);
    const bool on = known && (outputs & bit);
    const int x = left + heater * (GroupWidth + Gap);
    drawFan(x + 10, on, phase);
    rowBuffer.setTextColor(on ? TFT_GREEN : TFT_LIGHTGREY);
    char label[] = {'H', static_cast<char>('1' + heater), known ? '\0' : '?', '\0'};
    rowBuffer.drawString(label, x + 24, RowHeight / 2);
  }
}

void drawOtaBar(uint8_t percent) {
  constexpr int Margin = 6;
  constexpr int Height = 14;
  constexpr int Top = (RowHeight - Height) / 2;
  const int width = rowBuffer.width() - 2 * Margin;
  rowBuffer.drawRect(Margin, Top, width, Height, TFT_LIGHTGREY);
  if (percent <= 100) {
    const int filled = (width - 4) * percent / 100;
    if (filled) rowBuffer.fillRect(Margin + 2, Top + 2, filled, Height - 4, TFT_CYAN);
  }
}

void drawRow(unsigned row, float size, uint16_t foreground, uint16_t background, const char* text,
             uint16_t wifiIcon = 0, uint16_t tunnelIcon = 0, RowGraphic graphic = {}) {
  static char previous[5][40]{};
  static uint16_t previousColor[5]{};
  static uint16_t previousWifiIcon[5]{};
  static uint16_t previousTunnelIcon[5]{};
  static RowGraphic previousGraphic[5]{};
  if (showingSetup) {
    gh::ttgoDisplay().fillScreen(TFT_BLACK);
    showingSetup = false;
  }
  const uint8_t rowBit = 1U << row;
  if ((drawnRows & rowBit) && foreground == previousColor[row] && previousWifiIcon[row] == wifiIcon &&
      previousTunnelIcon[row] == tunnelIcon &&
      previousGraphic[row].kind == graphic.kind && previousGraphic[row].value == graphic.value &&
      previousGraphic[row].phase == graphic.phase &&
      strcmp(previous[row], text) == 0) return;

  rowBuffer.fillSprite(background);
  int textCenter = RowHeight / 2;
#if defined(GREENHOUSE_RELAY_MAINTENANCE) && defined(GREENHOUSE_WIFI_GATEWAY_VERSION)
  if (row == 4) {
    rowBuffer.setTextSize(1);
    textCenter = (RowHeight - rowBuffer.fontHeight()) / 2;
  }
#endif
  rowBuffer.setTextSize(size);
  rowBuffer.setTextColor(foreground);
  rowBuffer.drawString(text, 6, textCenter);
  if (wifiIcon) {
    const int x = rowBuffer.width() - 16;
    constexpr int y = (RowHeight - 24) / 2;
    rowBuffer.drawLine(x - 9, y + 8, x, y + 4, wifiIcon);
    rowBuffer.drawLine(x, y + 4, x + 9, y + 8, wifiIcon);
    rowBuffer.drawLine(x - 6, y + 12, x, y + 9, wifiIcon);
    rowBuffer.drawLine(x, y + 9, x + 6, y + 12, wifiIcon);
    rowBuffer.drawLine(x - 3, y + 15, x, y + 13, wifiIcon);
    rowBuffer.drawLine(x, y + 13, x + 3, y + 15, wifiIcon);
    rowBuffer.fillCircle(x, y + 18, 1, wifiIcon);
  }
  if (tunnelIcon) {
    const int x = rowBuffer.width() - (wifiIcon ? 43 : 16);
    constexpr int y = (RowHeight - 24) / 2;
    rowBuffer.drawRoundRect(x - 11, y + 8, 10, 8, 4, tunnelIcon);
    rowBuffer.drawRoundRect(x + 2, y + 8, 10, 8, 4, tunnelIcon);
    rowBuffer.drawFastHLine(x - 5, y + 11, 11, tunnelIcon);
  }
  if (graphic.kind == GraphicKind::BleBattery) drawBleBattery(graphic.value);
  if (graphic.kind == GraphicKind::HeaterStates) drawHeaterStates(graphic.value, graphic.phase);
  if (graphic.kind == GraphicKind::OtaProgress) drawOtaBar(graphic.value);
#ifdef GREENHOUSE_WIFI_GATEWAY_VERSION
  if (row == 4) {
#ifdef GREENHOUSE_RELAY_MAINTENANCE
    constexpr int VersionBottom = RowHeight;
#else
    constexpr int VersionBottom = RowHeight - 1;
#endif
    rowBuffer.setTextSize(1);
    rowBuffer.setTextColor(TFT_WHITE);
    rowBuffer.setTextDatum(lgfx::bottom_right);
    rowBuffer.drawString(GREENHOUSE_WIFI_GATEWAY_VERSION, rowBuffer.width() - 6, VersionBottom);
    rowBuffer.setTextDatum(lgfx::middle_left);
  }
#endif
  rowBuffer.pushSprite(&gh::ttgoDisplay(), 0, 7 + row * RowHeight);
  strlcpy(previous[row], text, sizeof(previous[row]));
  previousColor[row] = foreground;
  previousWifiIcon[row] = wifiIcon;
  previousTunnelIcon[row] = tunnelIcon;
  previousGraphic[row] = graphic;
  drawnRows |= rowBit;
}

void formatConditions(int16_t temperature, uint16_t humidity, char (&temp)[14], char (&rh)[12]) {
  if (gh::validTemperature(temperature)) snprintf(temp, sizeof(temp), "%.1f C", temperature / 100.0);
  else strlcpy(temp, "-- C", sizeof(temp));
  if (humidity <= 10000) snprintf(rh, sizeof(rh), "%.1f%%", humidity / 100.0);
  else strlcpy(rh, "--%", sizeof(rh));
}

void drawConditions(unsigned row, int16_t temperature, uint16_t humidity, RowGraphic graphic = {}) {
  char temp[14];
  char rh[12];
  formatConditions(temperature, humidity, temp, rh);
  char text[32];
  snprintf(text, sizeof(text), "%s   %s", temp, rh);
  const float size = graphic.kind == GraphicKind::BleBattery && rowBuffer.width() == 240 ? 1.5f : 2.0f;
  drawRow(row, size, TFT_WHITE, TFT_BLACK, text, 0, 0, graphic);
}

#ifdef GREENHOUSE_RELAY_MAINTENANCE
void drawRelayConditions(int16_t temperature, uint16_t humidity, uint8_t heaterOnMask) {
  constexpr unsigned Row = 1;
  constexpr uint8_t RowBit = 1U << Row;
  const uint8_t phase = fanPhase(heaterOnMask);
  static int16_t previousTemp;
  static uint16_t previousHumidity;
  static uint8_t previousMask;
  static uint8_t previousPhase;
  if ((drawnRows & RowBit) && previousTemp == temperature && previousHumidity == humidity &&
      previousMask == heaterOnMask && previousPhase == phase) return;

  char temp[14];
  char rh[12];
  formatConditions(temperature, humidity, temp, rh);
  rowBuffer.fillSprite(TFT_BLACK);
  rowBuffer.setTextSize(2);
  rowBuffer.setTextColor(TFT_WHITE);
  rowBuffer.drawString(temp, 6, RowHeight / 2);
  rowBuffer.drawString(rh, 102, RowHeight / 2);
  drawFan(rowBuffer.width() - 43, heaterOnMask & 1, phase);
  drawFan(rowBuffer.width() - 16, heaterOnMask & 2, phase);
  rowBuffer.pushSprite(&gh::ttgoDisplay(), 0, 7 + Row * RowHeight);
  previousTemp = temperature;
  previousHumidity = humidity;
  previousMask = heaterOnMask;
  previousPhase = phase;
  drawnRows |= RowBit;
}
#endif

#ifdef GREENHOUSE_T190_RELAY
void drawWifiDiagnostics(const gh::RelayMaintenanceWifi& wifi) {
  const bool active = gh::relayWifiDiagnosticsVisible();
  if (active != showingWifiDiagnostics) {
    showingWifiDiagnostics = active;
    showingSetup = false;
    drawnRows = 0;
    gh::ttgoDisplay().fillScreen(TFT_BLACK);
  }
  if (!active) return;

  drawRow(0, 2, TFT_WHITE, TFT_DARKGREEN, "Wi-Fi diagnostics");
  drawRow(1, 1.5f, wifi.connected ? TFT_GREEN : TFT_YELLOW, TFT_BLACK,
          wifi.ssid[0] ? wifi.ssid : wifi.enabled ? "Connecting to Wi-Fi" : "Maintenance Wi-Fi off");
  drawRow(2, 2, TFT_WHITE, TFT_BLACK, wifi.ip[0] ? wifi.ip : "No IP address");
  char text[40];
  if (wifi.connected) {
    snprintf(text, sizeof(text), "%ld dBm   Channel %ld", static_cast<long>(wifi.rssi),
             static_cast<long>(wifi.channel));
  } else if (wifi.enabled && wifi.disconnectReason) {
    snprintf(text, sizeof(text), "Disconnect reason %u", wifi.disconnectReason);
  } else {
    strlcpy(text, wifi.setup ? "Setup access point" : "Hold button 5s to toggle", sizeof(text));
  }
  drawRow(3, 1.5f, TFT_CYAN, TFT_BLACK, text);
  const bool remote = gh::remoteTunnelConnected();
  drawRow(4, 1.5f, remote ? TFT_GREEN : TFT_YELLOW, TFT_BLACK,
          remote ? "Remote connected" : "Remote offline");
}
#endif

}  // namespace

void gh::beginTtgoLoraDisplay() {
  beginTtgoDisplay();
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  rowBuffer.setColorDepth(8);
#else
  rowBuffer.setColorDepth(16);
#endif
  rowBuffer.createSprite(ttgoDisplay().width(), RowHeight);
  rowBuffer.setTextDatum(lgfx::middle_left);
  rowBuffer.setTextWrap(false);
}

#if defined(GREENHOUSE_LORA_GATEWAY) || defined(GREENHOUSE_RELAY_MAINTENANCE)
void gh::showTtgoLoraSetupWifi(const char* ssid, const char* password) {
  if (showingSetup) return;
  showingSetup = true;
  drawnRows = 0;
  auto& display = ttgoDisplay();
  display.fillScreen(TFT_BLACK);
  const String qr = setupWifiQr(ssid, password);
  display.qrcode(qr.c_str(), 6, 6, 123, 4, true);
  display.setTextSize(1);
  display.setTextColor(TFT_WHITE, TFT_BLACK);
  const int left = 134;
  display.drawString("Scan to join", left, 16);
  const String network(ssid);
  const int split = network.lastIndexOf('-') + 1;
  display.drawString(network.substring(0, split), left, 46);
  display.drawString(network.substring(split), left, 58);
  display.drawString(password, left, 79);
  display.drawString("Open in browser", left, 101);
  display.drawString("192.168.4.1", left, 113);
}
#endif

void gh::showTtgoLoraRelay(int16_t temperature, uint16_t humidity, int rssi, int snr,
                          uint32_t probes, uint32_t probeReplies, LoraDisplayLink link, uint8_t heaterOnMask) {
  uint16_t wifiIcon = 0;
  uint16_t tunnelIcon = 0;
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  const auto wifi = relayMaintenanceWifi();
#ifdef GREENHOUSE_T190_RELAY
  drawWifiDiagnostics(wifi);
  if (showingWifiDiagnostics) return;
#endif
  if (wifi.setup && !wifi.connected) {
    showTtgoLoraSetupWifi(relaySetupNetworkName(), gatewaySetupPassword());
    return;
  }
  const bool blinkOn = millis() % 1000 < 500;
  if (wifi.connected) wifiIcon = TFT_GREEN;
  else if (wifi.enabled && blinkOn) wifiIcon = TFT_YELLOW;
  if (wifi.enabled) tunnelIcon = tunnelStatusColor(remoteTunnelConnected(), blinkOn);
#endif
  drawRow(0, 2, TFT_WHITE, TFT_DARKGREEN, "Greenhouse BLE", wifiIcon, tunnelIcon);
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  drawRelayConditions(temperature, humidity, heaterOnMask);
#else
  (void)heaterOnMask;
  drawConditions(1, temperature, humidity);
#endif
  char text[40];
  if (rssi) {
    snprintf(text, sizeof(text), "%d dBm   SNR %d", rssi, snr);
    drawRow(2, 2, link == LoraDisplayLink::Connected ? TFT_CYAN : TFT_YELLOW, TFT_BLACK, text);
  } else {
    drawRow(2, 2, TFT_YELLOW, TFT_BLACK, "No LoRa reply yet");
  }
  uint16_t statusColor = TFT_WHITE;
  char status[32] = "Probe ACK --";
  if (probes) {
    snprintf(status, sizeof(status), "Probe ACK %lu%%",
             static_cast<unsigned long>(100ULL * probeReplies / probes));
  }
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  if (wifi.enabled) {
    const auto progress = firmwareDownloadProgress();
    switch (progress.phase) {
      case FirmwareDownloadPhase::Queued:
      case FirmwareDownloadPhase::Catalog:
        strlcpy(status, "OTA connecting", sizeof(status));
        statusColor = TFT_CYAN;
        break;
      case FirmwareDownloadPhase::Downloading:
        snprintf(status, sizeof(status), "OTA download %u%%", progress.percent);
        statusColor = TFT_CYAN;
        break;
      case FirmwareDownloadPhase::Verifying:
        strlcpy(status, "OTA verifying", sizeof(status));
        statusColor = TFT_CYAN;
        break;
      case FirmwareDownloadPhase::Restarting:
        strlcpy(status, "OTA rebooting", sizeof(status));
        statusColor = TFT_CYAN;
        break;
      case FirmwareDownloadPhase::Failed:
        strlcpy(status, "OTA failed", sizeof(status));
        statusColor = TFT_RED;
        break;
      case FirmwareDownloadPhase::Idle:
        break;
    }
  }
#endif
  drawRow(3, 2, statusColor, TFT_BLACK, status);
#ifdef GREENHOUSE_RELAY_MAINTENANCE
  if (wifi.enabled) {
    drawRow(4, 1.5f, wifi.connected ? TFT_GREEN : TFT_YELLOW, TFT_BLACK,
            wifi.connected ? wifi.ip : "Wi-Fi connecting");
    return;
  }
#endif
  switch (link) {
    case LoraDisplayLink::Waiting:
      drawRow(4, 2, TFT_YELLOW, TFT_BLACK, "Waiting for LoRa");
      break;
    case LoraDisplayLink::Failed:
      drawRow(4, 2, TFT_RED, TFT_BLACK, "LoRa fail");
      break;
    case LoraDisplayLink::Connected:
      drawRow(4, 2, TFT_GREEN, TFT_BLACK, "LoRa online");
      break;
  }
}

#ifdef GREENHOUSE_LORA_GATEWAY
#ifdef GREENHOUSE_FIRMWARE_PULL
void gh::showTtgoLoraGatewayUpdate(FirmwareDownloadProgress progress) {
  using Phase = FirmwareDownloadPhase;
  char status[24]{};
  uint8_t percent = progress.percent;
  switch (progress.phase) {
    case Phase::Idle: return;
    case Phase::Failed:
      drawRow(4, 1.5f, TFT_RED, TFT_BLACK, "OTA failed");
      return;
    case Phase::Queued:
    case Phase::Catalog:
      strlcpy(status, "OTA connecting", sizeof(status));
      percent = UnknownFirmwareUpdatePercent;
      break;
    case Phase::Downloading:
      if (percent <= 100) snprintf(status, sizeof(status), "OTA writing %u%%", percent);
      else strlcpy(status, "OTA writing", sizeof(status));
      break;
    case Phase::Verifying:
      strlcpy(status, "OTA verifying", sizeof(status));
      break;
    case Phase::Restarting:
      strlcpy(status, "OTA restarting", sizeof(status));
      break;
  }
  drawRow(2, 1, TFT_CYAN, TFT_BLACK, "", 0, 0, {GraphicKind::OtaProgress, percent});
  drawRow(4, 1.5f, TFT_CYAN, TFT_BLACK, status);
}
#endif

void gh::showTtgoLoraGateway(const char* ip, const char* clock, int16_t temperature, uint16_t humidity,
                            uint8_t batteryPercent, uint8_t heaterOutputs,
                            bool heard, bool online, bool remoteConnected) {
  const RowGraphic battery = batteryPercent <= 100 ? RowGraphic{GraphicKind::BleBattery, batteryPercent} : RowGraphic{};
  char text[40];
  snprintf(text, sizeof(text), "Wi-Fi   %s", clock);
  const uint16_t tunnelIcon = tunnelStatusColor(remoteConnected, millis() % 1000 < 500);
  drawRow(0, 2, TFT_WHITE, TFT_DARKGREEN, text, 0, tunnelIcon);
  drawRow(1, 2, TFT_CYAN, TFT_BLACK, *ip ? ip : "Connecting Wi-Fi");
  const uint8_t knownOn = heaterOutputs & (heaterOutputs >> 2) & 3;
  drawRow(3, rowBuffer.width() == 240 ? 1.5f : 2.0f, online ? TFT_GREEN : TFT_YELLOW, TFT_BLACK,
          online ? "LoRa online" : heard ? "LoRa offline" : "LoRa waiting",
          0, 0, {GraphicKind::HeaterStates, heaterOutputs, fanPhase(knownOn)});
#ifdef GREENHOUSE_FIRMWARE_PULL
  const auto progress = firmwareDownloadProgress();
  if (progress.phase != FirmwareDownloadPhase::Idle) {
    if (progress.phase == FirmwareDownloadPhase::Failed) {
      drawConditions(2, temperature, humidity, battery);
    }
    showTtgoLoraGatewayUpdate(progress);
    return;
  }
#endif
  drawConditions(2, temperature, humidity, battery);
  drawRow(4, 1.5f, remoteConnected ? TFT_GREEN : TFT_RED, TFT_BLACK,
          remoteConnected ? "Remote connected" : "Remote not connected");
}
#endif

#endif
