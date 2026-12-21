#include "Pages.h"
#include "WebLogin.h"

namespace {

const char Head[] PROGMEM = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Greenhouse</title>
<style>
  :root { color-scheme: light; font-family: system-ui, sans-serif; color: #23332b; background: #edf2eb; }
  * { box-sizing: border-box; }
  body { margin: 0; }
  header { background: #174937; color: white; }
  nav, main { width: min(940px, 100%); margin: auto; padding: 18px 22px; }
  nav { display: flex; justify-content: space-between; align-items: center; }
  nav a { color: white; text-underline-offset: 3px; }
  nav strong { font-size: 1.1rem; }
  h1 { margin: 0 0 12px; font-size: 1.7rem; }
  h2 { margin: 0 0 12px; font-size: 1.08rem; }
  section { background: white; border: 1px solid #d5dfd4; border-radius: 12px; padding: 18px; margin: 0 0 16px; }
  p { margin: 8px 0; }
  .muted, small { color: #4a6053; }
  #temperature { font-size: clamp(2.2rem, 8vw, 3.4rem); line-height: 1.1; font-weight: 650; }
  canvas { display: block; width: 100%; height: 245px; }
  table { width: 100%; border-collapse: collapse; text-align: left; font-variant-numeric: tabular-nums; }
  th, td { padding: 9px 5px; border-bottom: 1px solid #e0e8df; }
  td:last-child, th:last-child { text-align: right; }
  .controls { display: flex; align-items: center; justify-content: space-between; gap: 8px; margin-top: 12px; }
  button { background: #1d5a41; color: white; border: 0; border-radius: 6px; padding: 9px 12px; font: inherit; cursor: pointer; }
  button:disabled { background: #dce5db; color: #4a6053; cursor: default; }
  label { display: block; margin: 12px 0 6px; }
  input:not([type=checkbox]) { display: block; width: min(100%, 400px); padding: 9px; border: 1px solid #aebfb2; border-radius: 6px; font: inherit; }
  input[type=color] { width: 5rem; height: 2.5rem; padding: 4px; }
  form button { margin-top: 12px; }
  [hidden] { display: none; }
</style></head><body>
)HTML";

String escapeHtml(const String& value) {
  String escaped;
  for (size_t index = 0; index < value.length(); ++index) {
    switch (value[index]) {
      case '&': escaped += F("&amp;"); break;
      case '<': escaped += F("&lt;"); break;
      case '>': escaped += F("&gt;"); break;
      case '"': escaped += F("&quot;"); break;
      case '\'': escaped += F("&#39;"); break;
      default: escaped += value[index];
    }
  }
  return escaped;
}

}  // namespace

static const char Dashboard[] PROGMEM = R"HTML(
<header><nav><strong>Greenhouse</strong><a href="/settings">Settings</a></nav></header>
<main>
  <section aria-label="Latest reading">
    <h1>Latest temperature</h1>
    <div id="temperature">—</div>
    <p class="muted">Sensor battery <span id="battery">—</span></p>
    <p id="status" class="muted" role="status">Loading readings…</p>
  </section>
  <section>
    <h2>Temperature history</h2>
    <p id="chart-note" class="muted" hidden></p>
    <canvas id="chart" role="img" aria-label="Temperature over time in degrees Celsius" hidden></canvas>
  </section>
  <section id="history" hidden>
    <h2>Readings</h2>
    <table>
      <thead><tr><th scope="col">Local time</th><th scope="col">Temperature</th><th scope="col">Battery</th></tr></thead>
      <tbody id="rows"></tbody>
    </table>
    <div class="controls">
      <button id="newer" type="button">Newer</button>
      <span id="range"></span>
      <button id="older" type="button">Older</button>
    </div>
  </section>
</main>
<script>
  const element = id => document.getElementById(id);
  const invalid = -32768;
  const formatTemperature = value => value === invalid ? 'Probe unavailable' : (value / 100).toFixed(2) + ' °C';
  const formatBattery = millivolts => millivolts ? (millivolts / 1000).toFixed(2) + ' V' : '—';
  const localDate = new Intl.DateTimeFormat(undefined, {dateStyle: 'medium'});
  const tickDate = new Intl.DateTimeFormat(undefined, {month: 'short', day: 'numeric'});
  const localClock = new Intl.DateTimeFormat('en-GB', {
    hour: '2-digit', minute: '2-digit', second: '2-digit', hourCycle: 'h23'
  });
  const formatTimestamp = (timestamp, date) => {
    const time = timestamp * 1000;
    return date.format(time) + ' ' + localClock.format(time);
  };
  const pageSize = 40;
  let sampleInterval = 600;
  let rows = [];
  let currentPage = 0;

  function drawChart() {
    const canvas = element('chart');
    const note = element('chart-note');
    const points = rows.filter(row => row[0]).reverse();
    const valid = points.filter(row => row[1] !== invalid);
    note.hidden = valid.length > 0;
    canvas.hidden = valid.length === 0;
    if (canvas.hidden) {
      note.textContent = rows.length ? 'The graph needs a dated temperature reading.' : 'No readings recorded yet.';
      return;
    }
    const width = canvas.clientWidth;
    const height = canvas.clientHeight;
    const ratio = window.devicePixelRatio || 1;
    canvas.width = width * ratio;
    canvas.height = height * ratio;
    const ctx = canvas.getContext('2d');
    ctx.scale(ratio, ratio);
    const bounds = {left: 52, right: width - 9, top: 14, bottom: height - 33};
    const start = points[0][0];
    const end = points[points.length - 1][0];
    const values = valid.map(row => row[1] / 100);
    const lowest = Math.floor(Math.min(...values));
    const highest = Math.max(lowest + 2, Math.ceil(Math.max(...values)));
    const x = time => start === end ? (bounds.left + bounds.right) / 2 :
      bounds.left + (time - start) / (end - start) * (bounds.right - bounds.left);
    const y = degrees => bounds.bottom - (degrees - lowest) / (highest - lowest) * (bounds.bottom - bounds.top);
    ctx.font = '12px system-ui, sans-serif';
    ctx.fillStyle = '#4a6053';
    ctx.textAlign = 'right';
    ctx.textBaseline = 'middle';
    ctx.strokeStyle = '#d5dfd4';
    for (let tick = 0; tick <= 4; tick++) {
      const degrees = lowest + (highest - lowest) * tick / 4;
      ctx.fillText(degrees.toFixed(1), bounds.left - 7, y(degrees));
      ctx.beginPath();
      ctx.moveTo(bounds.left, y(degrees));
      ctx.lineTo(bounds.right, y(degrees));
      ctx.stroke();
    }
    ctx.textBaseline = 'top';
    ctx.textAlign = 'left';
    ctx.fillText(formatTimestamp(start, tickDate), bounds.left, bounds.bottom + 11);
    if (end !== start && width >= 340) {
      ctx.textAlign = 'right';
      ctx.fillText(formatTimestamp(end, tickDate), bounds.right, bounds.bottom + 11);
    }
    ctx.strokeStyle = '#1d7854';
    ctx.fillStyle = '#1d7854';
    ctx.lineWidth = 2;
    let previous = null;
    for (const point of points) {
      if (point[1] === invalid) {
        previous = null;
        continue;
      }
      const px = x(point[0]);
      const py = y(point[1] / 100);
      ctx.beginPath();
      if (previous && point[0] - previous[0] <= 3 * sampleInterval) {
        ctx.moveTo(x(previous[0]), y(previous[1] / 100));
        ctx.lineTo(px, py);
        ctx.stroke();
      } else {
        ctx.arc(px, py, 2.5, 0, 2 * Math.PI);
        ctx.fill();
      }
      previous = point;
    }
  }

  function showTable() {
    element('history').hidden = rows.length === 0;
    currentPage = Math.min(currentPage, Math.max(Math.ceil(rows.length / pageSize) - 1, 0));
    const offset = currentPage * pageSize;
    const body = element('rows');
    body.replaceChildren();
    for (const [timestamp, probe, battery] of rows.slice(offset, offset + pageSize)) {
      const row = body.insertRow();
      row.insertCell().textContent = timestamp ? formatTimestamp(timestamp, localDate) : 'Time unavailable';
      row.insertCell().textContent = formatTemperature(probe);
      row.insertCell().textContent = formatBattery(battery);
    }
    element('range').textContent = (offset + 1) + '–' + Math.min(offset + pageSize, rows.length) + ' of ' + rows.length;
    element('newer').disabled = offset === 0;
    element('older').disabled = offset + pageSize >= rows.length;
  }

  async function refresh() {
    try {
      const response = await fetch('/api/history', {cache: 'no-store'});
      if (!response.ok) throw new Error('History request failed');
      const data = await response.json();
      sampleInterval = data.interval;
      element('temperature').textContent = data.latest === null ? '—' : formatTemperature(data.latest);
      element('battery').textContent = formatBattery(data.batteryMv);
      const status = [data.sensor];
      if (data.alarm) status.push(data.alarm);
      if (!data.storage) status.push('History storage unavailable');
      if (!data.clock) status.push('Waiting for network time');
      element('status').textContent = status.join(' · ');
      rows = data.rows.reverse().sort((a, b) => b[0] - a[0]);
      showTable();
      drawChart();
    } catch (error) {
      element('status').textContent = 'Could not load readings. Retrying…';
    }
  }

  element('newer').onclick = () => { currentPage--; showTable(); };
  element('older').onclick = () => { currentPage++; showTable(); };
  window.addEventListener('resize', drawChart);
  refresh();
  setInterval(refresh, 30000);
</script></body></html>
)HTML";

String settingsPage(const String& csrf, const char* ssid, bool wifiPasswordSaved,
                    const char* pushToken, const char* pushUser, int16_t lowerLimit, int16_t upperLimit,
                    bool lowerAlert, bool upperAlert, bool offlineAlert, const String& pushStatus,
                    uint16_t interval, bool paired,
                    const char* pairingStatus, const TemperatureLedSettings* temperatureLed) {
  const String field = String(F("<input type=\"hidden\" name=\"csrf\" value=\"")) + csrf + F("\">");
  String page;
  page.reserve(temperatureLed ? 7500 : 6500);
  page += FPSTR(Head);
  page += F("<header><nav><strong>Greenhouse</strong><a href=\"/history\">History</a></nav></header>"
            "<main><h1>Settings</h1><section><h2>Home Wi-Fi</h2>"
            "<p class=\"muted\">Enter your 2.4 GHz network. Leave the password blank to keep "
            "the saved password for the same network. Clear the network name to use setup Wi-Fi only.</p>"
            "<form method=\"post\" action=\"/settings/wifi\">");
  page += field;
  page += F("<label for=\"ssid\">Network name</label><input id=\"ssid\" name=\"ssid\" maxlength=\"32\" value=\"");
  page += escapeHtml(ssid);
  page += F("\"><label for=\"wifiPassword\">Wi-Fi password</label><input id=\"wifiPassword\" "
            "name=\"wifiPassword\" type=\"password\" maxlength=\"63\" autocomplete=\"new-password\">"
            "<label><input type=\"checkbox\" name=\"open\"");
  if (*ssid && !wifiPasswordSaved) {
    page += F(" checked");
  }
  page += F("> Open network</label><button>Save Wi-Fi</button></form></section>"
            "<section><h2>Setup Wi-Fi</h2><p class=\"muted\">The proxy and paired sensor use this password "
            "for their setup networks. The sensor applies it on its next successful poll.</p>"
            "<form method=\"post\" action=\"/settings/setup-wifi\">");
  page += field;
  page += F("<label for=\"setupPassword\">Setup Wi-Fi password</label>"
            "<input id=\"setupPassword\" name=\"setupPassword\" type=\"password\" minlength=\"8\" maxlength=\"32\" "
            "required autocomplete=\"new-password\"><button>Save setup Wi-Fi password</button></form></section>"
            "<section><h2>Sensor pairing</h2><p class=\"muted\">");
  page += paired ? F("A sensor is paired. ") : F("No sensor is paired. ");
  page += escapeHtml(pairingStatus);
  page += F("</p><p>Enter the same password on both boards during the five-minute pairing window.</p>"
            "<form method=\"post\" action=\"/settings/radio\">");
  page += field;
  page += F("<label for=\"radioPassword\">Pairing password</label>"
            "<input id=\"radioPassword\" name=\"radioPassword\" type=\"password\" pattern=\"[ -~]{6,64}\" "
            "minlength=\"6\" maxlength=\"64\" required autocomplete=\"new-password\" "
            "title=\"6 to 64 printable characters\">"
            "<button id=\"generate-radio\" type=\"button\">Generate password</button> "
            "<button>Start pairing</button></form></section>"
            "<section><h2>Sampling</h2><p class=\"muted\">The sensor applies the new interval "
            "after its next acknowledged reading.</p><form method=\"post\" action=\"/settings/sampling\">");
  page += field;
  page += F("<label for=\"interval\">Interval (seconds)</label><input id=\"interval\" name=\"interval\" "
            "type=\"number\" min=\"10\" max=\"3600\" required value=\"");
  page += String(interval);
  page += F("\"><button>Save interval</button></form></section>"
            "<section><h2>Temperature limits</h2><form method=\"post\" action=\"/settings/temperature\">");
  page += field;
  page += F("<label for=\"lowerLimit\">Lower limit (°C)</label><input id=\"lowerLimit\" name=\"lowerLimit\" "
            "type=\"number\" min=\"-55\" max=\"125\" step=\"0.01\" required value=\"");
  page += String(lowerLimit / 100.0, 2);
  page += F("\"><label><input type=\"checkbox\" name=\"lowerAlert\"");
  if (lowerAlert) {
    page += F(" checked");
  }
  page += F("> Alarm below the lower limit</label>"
            "<label for=\"upperLimit\">Upper limit (°C)</label><input id=\"upperLimit\" name=\"upperLimit\" "
            "type=\"number\" min=\"-55\" max=\"125\" step=\"0.01\" required value=\"");
  page += String(upperLimit / 100.0, 2);
  page += F("\"><label><input type=\"checkbox\" name=\"upperAlert\"");
  if (upperAlert) {
    page += F(" checked");
  }
  page += F("> Alarm above the upper limit</label><button>Save limits</button></form></section>");
  if (temperatureLed) {
    char color[8];
    snprintf(color, sizeof(color), "#%06lx", static_cast<unsigned long>(temperatureLed->color));
    page += F("<section><h2>Temperature alarm LED</h2><p class=\"muted\">"
              "The CYD's RGB LED flashes while the temperature is outside the configured limits.</p>"
              "<form method=\"post\" action=\"/settings/alarm-led\">");
    page += field;
    page += F("<label><input type=\"checkbox\" name=\"ledEnabled\" value=\"1\"");
    if (temperatureLed->enabled) {
      page += F(" checked");
    }
    page += F("> Enable LED flashes</label>"
              "<label for=\"ledBrightness\">Brightness (%)</label><input id=\"ledBrightness\" name=\"ledBrightness\" "
              "type=\"number\" min=\"1\" max=\"");
    page += String(MaxTemperatureLedBrightness);
    page += F("\" required value=\"");
    page += String(temperatureLed->brightness);
    page += F("\"><label for=\"ledColor\">Flash color</label>"
              "<input id=\"ledColor\" name=\"ledColor\" type=\"color\" value=\"");
    page += color;
    page += F("\"><label for=\"ledPeriod\">Flash period (seconds)</label><input id=\"ledPeriod\" name=\"ledPeriod\" "
              "type=\"number\" min=\"1\" max=\"");
    page += String(MaxTemperatureLedPeriod);
    page += F("\" required value=\"");
    page += String(temperatureLed->periodSeconds);
    page += F("\"><button>Save LED settings</button></form></section>");
  }
  page += F("<section><h2>Pushover</h2><p class=\"muted\">");
  if (*pushToken && *pushUser) {
    page += F("Both Pushover keys are saved.");
  } else if (*pushToken) {
    page += F("Application token saved. Enter a user or group key.");
  } else if (*pushUser) {
    page += F("User key saved. Enter an application token.");
  } else {
    page += F("Enter both keys from your Pushover account.");
  }
  page += F("</p><form method=\"post\" action=\"/settings/pushover\">");
  page += field;
  page += F("<label for=\"token\">Application API token</label><input id=\"token\" name=\"token\" "
            "type=\"password\" maxlength=\"30\" autocomplete=\"new-password\" value=\"");
  page += escapeHtml(pushToken);
  page += F("\"><label for=\"user\">User or group key</label><input id=\"user\" name=\"user\" "
            "type=\"password\" maxlength=\"30\" autocomplete=\"new-password\" value=\"");
  page += escapeHtml(pushUser);
  page += F("\"><label><input type=\"checkbox\" id=\"show-push\"> Show saved Pushover keys</label>"
            "<label><input type=\"checkbox\" name=\"clear\"> Clear both saved keys</label>"
            "<label><input type=\"checkbox\" name=\"offlineAlert\"");
  if (offlineAlert) {
    page += F(" checked");
  }
  page += F("> Alert after three sampling intervals without readings</label>"
            "<button>Save Pushover</button></form>"
            "<form method=\"post\" action=\"/settings/test\">");
  page += field;
  page += F("<button>Send test notification</button></form><p role=\"status\">");
  page += escapeHtml(pushStatus);
  page += F("</p><p><a href=\"/settings\">Refresh notification status</a></p></section>"
            "<section><h2>Login</h2><p>Use 8 to 64 printable characters. Enter <code>admin</code> "
            "to restore the default web password.</p>");
  page += gh::passwordForm("/settings/password", csrf);
  page += F("</section></main>"
            "<script>"
            "document.getElementById('show-push').onchange = e => {"
            "  for (const id of ['token', 'user']) document.getElementById(id).type = e.target.checked ? 'text' : 'password';"
            "};"
            "document.getElementById('generate-radio').onclick = () => {"
            "  const field = document.getElementById('radioPassword');"
            "  const alphabet = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_';"
            "  const bytes = crypto.getRandomValues(new Uint8Array(6));"
            "  field.value = Array.from(bytes, b => alphabet[b % alphabet.length]).join('');"
            "  field.type = 'text'; field.select();"
            "};"
            "</script></body></html>");
  return page;
}

void sendDashboard(WebServer& web) {
  web.setContentLength(CONTENT_LENGTH_UNKNOWN);
  web.send(200, "text/html; charset=utf-8", "");
  web.sendContent_P(Head);
  web.sendContent_P(Dashboard);
  web.sendContent("");
}
