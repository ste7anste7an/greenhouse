#ifdef GREENHOUSE_UNIT_C6L

#include "UnitC6lRelayDisplay.h"
#include "SetupWifi.h"
#include "BleThermometers.h"
#include "FirmwareUpdate.h"
#include "RelayMaintenance.h"

#include <M5Unified.h>

namespace {

constexpr int Width = 64;
constexpr int Height = 48;
constexpr int TitleHeight = 9;
constexpr int StatusTop = 10;
constexpr float IpTextWidthScale = 1.4f;
constexpr uint8_t Ink = 1;
constexpr uint8_t Background = 0;
static_assert(7 * 6 * IpTextWidthScale <= Width - 4, "A pair of full IPv4 octets must fit");

enum class ScreenView : uint8_t { Main, WifiIp, Lora, Ble, Ota };
constexpr const char* Titles[] = {GREENHOUSE_WIFI_GATEWAY_VERSION, "Wi-Fi IP", "LoRa link", "BLE sensor", "OTA update"};

M5Canvas frame(&M5.Display);
bool displayReady;
ScreenView selectedView = ScreenView::Main;
bool wifiWasEnabled;

struct Screen {
  char rows[4][19];
  uint8_t heaterMask;
  gh::LoraDisplayLink link;
  bool ble;
  bool wifi;
  ScreenView view;
  uint8_t otaPercent;
};
Screen previous{};

void drawLine(const char* label, int y, float height = 1) {
  constexpr int TextWidth = Width - 4;
  frame.setTextSize(height);
  const int width = frame.textWidth(label);
  if (width > TextWidth) frame.setTextSize(height * TextWidth / width, height);
  frame.drawString(label, Width / 2, y);
}

void drawTitle(ScreenView view) {
  frame.fillRect(0, 0, Width, TitleHeight, Ink);
  frame.setTextSize(1);
  frame.setTextColor(Background);
  frame.drawString(Titles[static_cast<uint8_t>(view)], Width / 2, 0);
  frame.setTextColor(Ink);
}

void formatIpRows(Screen& screen, const char* ip, bool wifiEnabled) {
  const char* firstDot = strchr(ip, '.');
  const char* middle = firstDot ? strchr(firstDot + 1, '.') : nullptr;
  if (!middle) {
    strlcpy(screen.rows[0], wifiEnabled ? "Joining Wi-Fi" : "Wi-Fi off", sizeof(screen.rows[0]));
    return;
  }
  snprintf(screen.rows[0], sizeof(screen.rows[0]), "%.*s", static_cast<int>(middle - ip), ip);
  strlcpy(screen.rows[1], middle + 1, sizeof(screen.rows[1]));
}

void drawRadio(gh::LoraDisplayLink link) {
  frame.drawLine(1, StatusTop + 3, 5, StatusTop + 6, Ink);
  frame.drawLine(9, StatusTop + 3, 5, StatusTop + 6, Ink);
  frame.drawFastVLine(5, StatusTop + 4, 6, Ink);
  if (link == gh::LoraDisplayLink::Connected) {
    frame.drawFastVLine(8, StatusTop + 7, 3, Ink);
    frame.drawFastVLine(11, StatusTop + 5, 5, Ink);
    frame.drawFastVLine(14, StatusTop + 2, 8, Ink);
  } else if (link == gh::LoraDisplayLink::Failed) {
    frame.drawLine(9, StatusTop + 7, 13, StatusTop + 3, Ink);
    frame.drawLine(9, StatusTop + 3, 13, StatusTop + 7, Ink);
  }
}

void drawBluetooth(bool live) {
  frame.drawFastVLine(22, StatusTop + 1, 9, Ink);
  if (!live) {
    frame.drawPixel(25, StatusTop + 4, Ink);
    frame.drawPixel(25, StatusTop + 7, Ink);
    return;
  }
  frame.drawLine(22, StatusTop + 1, 25, StatusTop + 3, Ink);
  frame.drawLine(25, StatusTop + 3, 19, StatusTop + 8, Ink);
  frame.drawLine(19, StatusTop + 3, 25, StatusTop + 8, Ink);
  frame.drawLine(25, StatusTop + 8, 22, StatusTop + 10, Ink);
}

void drawHeater(int x, const char* number, bool on) {
  if (on) frame.fillRect(x, StatusTop, 10, 11, Ink);
  else frame.drawRect(x, StatusTop, 10, 11, Ink);
  frame.setTextSize(1);
  frame.setTextColor(on ? Background : Ink);
  frame.drawString(number, x + 5, StatusTop + 2);
  frame.setTextColor(Ink);
}

void drawWifi() {
  frame.drawLine(52, StatusTop + 4, 55, StatusTop + 2, Ink);
  frame.drawFastHLine(56, StatusTop + 1, 3, Ink);
  frame.drawLine(59, StatusTop + 2, 62, StatusTop + 4, Ink);
  frame.drawLine(54, StatusTop + 6, 56, StatusTop + 5, Ink);
  frame.drawLine(58, StatusTop + 5, 60, StatusTop + 6, Ink);
  frame.drawPixel(57, StatusTop + 8, Ink);
}

void drawStatusIcons(const Screen& screen) {
  drawRadio(screen.link);
  drawBluetooth(screen.ble);
  drawHeater(29, "1", screen.heaterMask & 1);
  drawHeater(40, "2", screen.heaterMask & 2);
  if (screen.wifi) drawWifi();
}

bool formatOtaProgress(Screen& screen, gh::FirmwareDownloadProgress progress) {
  using Phase = gh::FirmwareDownloadPhase;
  const char* label = "";
  bool showPercent = false;
  switch (progress.phase) {
    case Phase::Idle:
    case Phase::Failed:
      return false;
    case Phase::Queued:
      label = "Connecting";
      break;
    case Phase::Catalog:
      label = "Checking";
      break;
    case Phase::Downloading:
      label = "Writing";
      showPercent = progress.percent <= 100;
      break;
    case Phase::Verifying:
      label = "Verifying";
      showPercent = true;
      break;
    case Phase::Restarting:
      label = "Restarting";
      showPercent = true;
      break;
  }
  screen.view = ScreenView::Ota;
  screen.otaPercent = progress.percent;
  strlcpy(screen.rows[0], label, sizeof(screen.rows[0]));
  if (showPercent) snprintf(screen.rows[1], sizeof(screen.rows[1]), "%u%%", progress.percent);
  return true;
}

void drawOtaProgress(const Screen& screen) {
  drawStatusIcons(screen);
  frame.setTextSize(1);
  frame.drawString(screen.rows[0], Width / 2, 22);
  if (screen.rows[1][0]) frame.drawString(screen.rows[1], Width / 2, 31);
  constexpr int Border = 4;
  constexpr int BarWidth = Width - 2 * Border;
  constexpr int BarTop = 40;
  constexpr int BarHeight = 8;
  frame.drawRect(Border, BarTop, BarWidth, BarHeight, Ink);
  if (screen.otaPercent <= 100) {
    const int filled = (BarWidth - 4) * screen.otaPercent / 100;
    if (filled) frame.fillRect(Border + 2, BarTop + 2, filled, BarHeight - 4, Ink);
  }
}

}  // namespace

void gh::beginUnitC6lRelayDisplay() {
  auto config = M5.config();
  config.fallback_board = m5::board_t::board_M5UnitC6L;
  config.internal_spk = false;
  config.internal_mic = false;
  M5.begin(config);
  frame.setPsram(false);
  frame.setColorDepth(1);
  displayReady = frame.createSprite(Width, Height) != nullptr;
  frame.setBitmapColor(TFT_WHITE, TFT_BLACK);
  frame.setFont(&fonts::Font0);
  frame.setTextDatum(lgfx::textdatum_t::top_center);
  frame.setTextColor(Ink);
}

bool gh::unitC6lButtonPressed() {
  M5.update();
  return M5.BtnA.isPressed();
}

void gh::cycleUnitC6lScreen() {
  constexpr auto PageCount = static_cast<uint8_t>(ScreenView::Ota);
  if (previous.view == ScreenView::Ota) return;
  selectedView = static_cast<ScreenView>((static_cast<uint8_t>(selectedView) + 1) % PageCount);
}

void gh::showUnitC6lMain() { selectedView = ScreenView::Main; }

void gh::showUnitC6lRelay(const LoraReport& sample, LoraDisplayLink link, uint8_t heaterOnMask,
                          uint32_t node, bool hasSignal, int rssi, int snr) {
  if (!displayReady) return;
  const uint32_t now = millis();
  const auto wifi = relayMaintenanceWifi();
  if (wifiWasEnabled && !wifi.enabled) showUnitC6lMain();
  wifiWasEnabled = wifi.enabled;

  Screen current{};
  current.view = selectedView;
  const bool updating = formatOtaProgress(current, firmwareUpdateProgress());
  if (updating || current.view == ScreenView::Main) {
    current.link = link;
    current.heaterMask = heaterOnMask;
    current.ble = gh::validRssi(sample.bleRssi);
    current.wifi = wifi.enabled && (wifi.connected || wifi.setup || (now / 500) % 2 == 0);
  }
  if (updating) {
    showUnitC6lMain();
  } else if (current.view == ScreenView::WifiIp) {
    if (wifi.setup && !wifi.connected) {
      strlcpy(current.rows[0], wifi.ip, sizeof(current.rows[0]));
      strlcpy(current.rows[1], "Setup key", sizeof(current.rows[1]));
      const char* password = gatewaySetupPassword();
      snprintf(current.rows[2], sizeof(current.rows[2]), "%.8s", password);
      snprintf(current.rows[3], sizeof(current.rows[3]), "%.8s", password + 8);
    } else {
      formatIpRows(current, wifi.ip, wifi.enabled);
    }
  } else if (current.view == ScreenView::Lora) {
    const char* status = link == LoraDisplayLink::Connected ? "Connected" :
                         link == LoraDisplayLink::Failed ? "No reply" : "Waiting";
    strlcpy(current.rows[0], status, sizeof(current.rows[0]));
    if (hasSignal && rssi < 0) {
      snprintf(current.rows[1], sizeof(current.rows[1]), "%d dBm", rssi);
      snprintf(current.rows[2], sizeof(current.rows[2]), "SNR %d dB", snr);
    } else {
      strlcpy(current.rows[1], "RSSI --", sizeof(current.rows[1]));
      strlcpy(current.rows[2], "SNR --", sizeof(current.rows[2]));
    }
    snprintf(current.rows[3], sizeof(current.rows[3]), "ID %08lX", static_cast<unsigned long>(node));
  } else if (current.view == ScreenView::Ble) {
    const bool receiving = validRssi(sample.bleRssi);
    strlcpy(current.rows[0], receiving ? "Receiving" : "No signal", sizeof(current.rows[0]));
    if (sample.battery <= 100) {
      snprintf(current.rows[1], sizeof(current.rows[1]), "BAT %u%%", sample.battery);
    }
    if (receiving) {
      snprintf(current.rows[2], sizeof(current.rows[2]), "%d dBm", sample.bleRssi);
    } else {
      strlcpy(current.rows[2], "RSSI --", sizeof(current.rows[2]));
    }
  } else {
    if (validTemperature(sample.temperature)) {
      snprintf(current.rows[0], sizeof(current.rows[0]), "%.1f C", sample.temperature / 100.0);
    } else {
      strlcpy(current.rows[0], "-- C", sizeof(current.rows[0]));
    }
    if (sample.humidity != InvalidHumidity) {
      snprintf(current.rows[1], sizeof(current.rows[1]), "%.1f %%", sample.humidity / 100.0);
    } else {
      strlcpy(current.rows[1], "-- %", sizeof(current.rows[1]));
    }
  }

  if (memcmp(&current, &previous, sizeof(current)) == 0) return;
  previous = current;
  frame.fillScreen(Background);
  drawTitle(current.view);
  if (current.view == ScreenView::Ota) {
    drawOtaProgress(current);
  } else if (current.view == ScreenView::WifiIp) {
    if (current.rows[3][0]) {
      for (int i = 0; i < 4; ++i) drawLine(current.rows[i], 11 + i * 9);
    } else if (current.rows[1][0]) {
      frame.setTextSize(IpTextWidthScale, 2);
      frame.drawString(current.rows[0], Width / 2, 10);
      frame.drawString(current.rows[1], Width / 2, 29);
    } else {
      drawLine(current.rows[0], 23);
    }
  } else if (current.view == ScreenView::Lora) {
    for (int i = 0; i < 4; ++i) drawLine(current.rows[i], 11 + i * 9);
  } else if (current.view == ScreenView::Ble) {
    drawLine(current.rows[0], 11);
    drawLine(current.rows[1], 22, 1.4f);
    drawLine(current.rows[2], 35, 1.4f);
  } else {
    drawStatusIcons(current);
    drawLine(current.rows[0], 22, 1.4f);
    drawLine(current.rows[1], 35, 1.4f);
  }
  frame.pushSprite(0, 0);
}

#endif
