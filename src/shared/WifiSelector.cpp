#if defined(GREENHOUSE_RELAY_MAINTENANCE) || (defined(GREENHOUSE_TTGO_LORA) && defined(GREENHOUSE_LORA_GATEWAY))

#include "WifiSelector.h"

#include <WebServer.h>
#include <WiFi.h>
#include <algorithm>
#include <memory>
#include <new>

namespace {

bool scanning;
String results;
uint32_t completedAt;
constexpr uint32_t ResultLifetimeMs = 20000;

void appendJsonString(String& result, const String& value) {
  result += '"';
  for (size_t i = 0; i < value.length(); ++i) {
    const auto byte = static_cast<unsigned char>(value[i]);
    if (byte < 32) {
      char escape[7];
      snprintf(escape, sizeof(escape), "\\u%04x", static_cast<unsigned>(byte));
      result += escape;
    } else {
      if (byte == '"' || byte == '\\') result += '\\';
      result += static_cast<char>(byte);
    }
  }
  result += '"';
}

void appendWifiSelector(String& page) {
  page += F(R"HTML(
<p><button type="button" id="scan-wifi">Scan Wi-Fi networks</button></p>
<label for="wifi-networks">Nearby networks</label>
<select id="wifi-networks" disabled><option value="">Scan to list networks</option></select>
<p id="wifi-scan-status" role="status"></p>
<script>
document.addEventListener('DOMContentLoaded', () => {
  const button = document.getElementById('scan-wifi');
  const list = document.getElementById('wifi-networks');
  const status = document.getElementById('wifi-scan-status');
  const fields = button.form.elements;
  const showPassword = document.getElementById('show-wifi-password');
  showPassword.addEventListener('change', () => {
    fields.wifiPassword.type = showPassword.checked ? 'text' : 'password';
  });
  list.addEventListener('change', () => {
    if (!list.value) return;
    const selected = list.options[list.selectedIndex];
    fields.ssid.value = selected.value;
    fields.open.checked = selected.dataset.open === 'true';
  });
  button.addEventListener('click', async () => {
    button.disabled = true;
    list.disabled = true;
    list.replaceChildren(new Option('Choose a network', ''));
    status.textContent = 'Scanning for Wi-Fi networks…';
    try {
      const started = await fetch('api/wifi/scan', {
        method: 'POST', body: new URLSearchParams({csrf: fields.csrf.value})
      });
      if (!started.ok) throw new Error();
      const until = Date.now() + 18000;
      let networks;
      while (Date.now() < until) {
        const response = await fetch('api/wifi/scan', {cache: 'no-store'});
        if (response.status !== 202) {
          if (!response.ok) throw new Error();
          networks = await response.json();
          break;
        }
        await new Promise(resolve => setTimeout(resolve, 600));
      }
      if (!networks) throw new Error();
      for (const network of networks) {
        const option = new Option(
          network.ssid + ' · ' + network.rssi + ' dBm · ' + network.bssid, network.ssid);
        option.dataset.open = network.open;
        list.add(option);
      }
      list.disabled = !networks.length;
      status.textContent = networks.length ? 'Select a network or enter its name manually.' : 'No visible networks found.';
    } catch {
      status.textContent = 'Wi-Fi scan unavailable. Try again or enter the name manually.';
    } finally {
      button.disabled = false;
    }
  });
});
</script>
)HTML");
}

String escapeWifiSsid(const char* ssid) {
  String escaped;
  for (; *ssid; ++ssid) {
    switch (*ssid) {
      case '&': escaped += F("&amp;"); break;
      case '"': escaped += F("&quot;"); break;
      case '<': escaped += F("&lt;"); break;
      case '>': escaped += F("&gt;"); break;
      default: escaped += *ssid;
    }
  }
  return escaped;
}

}  // namespace

void gh::connectToStrongestWifi(const char* ssid, const char* password) {
  WiFi.setScanMethod(WIFI_ALL_CHANNEL_SCAN);
  WiFi.setSortMethod(WIFI_CONNECT_AP_BY_SIGNAL);
  WiFi.begin(ssid, password);
}

void gh::appendWifiSettings(String& page, const __FlashStringHelper* action, const String& csrf,
                            const char* ssid, bool wifiPasswordSaved) {
  page += F("<section><h2>Home Wi-Fi</h2>"
            "<p class=\"muted\">Enter your 2.4 GHz network. Leave the password blank to keep "
            "the saved password for the same network. Clear the network name to use setup Wi-Fi only.</p>"
            "<form method=\"post\" action=\"");
  page += action;
  page += F("\"><input type=\"hidden\" name=\"csrf\" value=\"");
  page += csrf;
  page += F("\">");
  if (WiFi.status() == WL_CONNECTED) {
    page += F("<p>Connected access point: ");
    page += escapeWifiSsid(WiFi.SSID().c_str());
    page += F(" · ");
    page += WiFi.BSSIDstr();
    page += F(" · ");
    page += WiFi.RSSI();
    page += F(" dBm</p>");
  }
  appendWifiSelector(page);
  page += F("<label for=\"ssid\">Network name</label><input id=\"ssid\" name=\"ssid\" maxlength=\"32\" value=\"");
  page += escapeWifiSsid(ssid);
  page += F("\"><label for=\"wifiPassword\">Wi-Fi password</label><input id=\"wifiPassword\" "
            "name=\"wifiPassword\" type=\"password\" maxlength=\"63\" autocomplete=\"new-password\">"
            "<label><input type=\"checkbox\" id=\"show-wifi-password\" aria-controls=\"wifiPassword\" "
            "autocomplete=\"off\"> Show Wi-Fi password</label>"
            "<label><input type=\"checkbox\" name=\"open\"");
  if (*ssid && !wifiPasswordSaved) page += F(" checked");
  page += F("> Open network</label><button>Save Wi-Fi</button></form></section>"
            "<section><h2>Setup Wi-Fi</h2><p>If the gateway cannot join your network, connect to its "
            "setup access point using the password shown on its display, then open "
            "<a href=\"http://192.168.4.1/\">192.168.4.1</a>.</p></section>");
}

void gh::startWifiScan(WebServer& web) {
  web.sendHeader("Cache-Control", "no-store");
  if (!scanning) {
    results = String();
    // The Arduino scan timeout is derived from the per-channel limit.
    if (WiFi.scanNetworks(true) == WIFI_SCAN_FAILED) {
      web.send(503, "text/plain", "Wi-Fi scan could not start.");
      return;
    }
    scanning = true;
  }
  web.send(202, "text/plain", "Wi-Fi scan started.");
}

void gh::sendWifiScan(WebServer& web) {
  web.sendHeader("Cache-Control", "no-store");
  if (scanning) {
    web.send(202, "text/plain", "Scanning.");
  } else if (results.length()) {
    web.send(200, "application/json", results);
  } else {
    web.send(503, "text/plain", "Scan results unavailable.");
  }
}

void gh::serviceWifiScan() {
  if (!scanning) {
    if (results.length() && millis() - completedAt >= ResultLifetimeMs) results = String();
    return;
  }
  const int found = WiFi.scanComplete();
  if (found == WIFI_SCAN_RUNNING) return;
  // Arduino's indexed scan getters take an 8-bit AP index.
  const int count = std::min(found, 256);
  scanning = false;
  completedAt = millis();
  if (count >= 0) {
    auto order = std::unique_ptr<uint16_t[]>(new (std::nothrow) uint16_t[count ? count : 1]);
    if (order && results.reserve(2 + count * 92)) {
      for (int i = 0; i < count; ++i) order[i] = i;
      std::sort(order.get(), order.get() + count, [](uint16_t a, uint16_t b) {
        return WiFi.RSSI(a) > WiFi.RSSI(b);
      });
      results = "[";
      for (int i = 0; i < count; ++i) {
        const uint16_t index = order[i];
        if (i) results += ',';
        results += F("{\"ssid\":");
        appendJsonString(results, WiFi.SSID(index));
        results += F(",\"rssi\":");
        results += WiFi.RSSI(index);
        results += F(",\"bssid\":");
        appendJsonString(results, WiFi.BSSIDstr(index));
        results += WiFi.encryptionType(index) == WIFI_AUTH_OPEN ? F(",\"open\":true}") : F(",\"open\":false}");
      }
      results += ']';
    }
  }
  WiFi.scanDelete();
}

bool gh::wifiScanInProgress() { return scanning; }

#endif
