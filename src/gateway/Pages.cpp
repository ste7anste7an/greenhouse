#include "Pages.h"
#ifndef GREENHOUSE_DISABLE_WEB_LOGIN
#include "WebLogin.h"
#endif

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
  canvas { display: block; width: 100%; height: 245px; touch-action: pan-y; cursor: crosshair; }
  .chart-controls { display: flex; flex-wrap: wrap; align-items: flex-end; gap: 12px; margin-bottom: 10px; }
  .chart-controls label { margin-top: 0; }
  .chart-zoom { display: flex; flex-wrap: wrap; gap: 6px; }
  #chart-plot { position: relative; }
  #chart-selection { position: absolute; top: 14px; bottom: 33px; pointer-events: none; background: #1d785433; border-inline: 1px solid #1d7854; }
  .reading-table-scroll { overflow-x: auto; }
  table { width: 100%; border-collapse: collapse; text-align: left; font-variant-numeric: tabular-nums; }
  th, td { padding: 9px 5px; border-bottom: 1px solid #e0e8df; }
  td:last-child, th:last-child { text-align: right; }
  .controls { display: flex; align-items: center; justify-content: space-between; gap: 8px; margin-top: 12px; }
  button { background: #1d5a41; color: white; border: 0; border-radius: 6px; padding: 9px 12px; font: inherit; cursor: pointer; }
  button:disabled { background: #dce5db; color: #4a6053; cursor: default; }
  label { display: block; margin: 12px 0 6px; }
  input:not([type=checkbox]) { display: block; width: min(100%, 400px); padding: 9px; border: 1px solid #aebfb2; border-radius: 6px; font: inherit; }
  input[type=color] { width: 5rem; height: 2.5rem; padding: 4px; }
  select { display: block; max-width: 100%; padding: 8px; border: 1px solid #aebfb2; border-radius: 6px; font: inherit; }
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
    <p id="humidity-line" hidden>Relative humidity <span id="humidity">—</span></p>
    <p id="pressure-line" hidden>Atmospheric pressure <span id="pressure">—</span></p>
    <p class="muted">Sensor battery <span id="battery">—</span></p>
    <p id="zigbee-link" class="muted" hidden></p>
    <p id="status" class="muted" role="status">Loading readings…</p>
  </section>
  <section>
    <h2>History chart</h2>
    <div class="chart-controls">
      <div>
        <label for="history-metric">Measurement</label>
        <select id="history-metric">
          <option value="temperature">Temperature (°C)</option>
          <option value="humidity" id="humidity-option" disabled>Humidity (% RH)</option>
          <option value="pressure" id="pressure-option" hidden disabled>Pressure (hPa)</option>
          <option value="battery" id="battery-option">Battery</option>
          <option value="ble-rssi" id="ble-rssi-option" hidden disabled>BLE signal strength (dBm)</option>
          <option value="wifi-rssi" id="wifi-rssi-option" hidden disabled>Wi-Fi signal strength (dBm)</option>
        </select>
      </div>
      <div>
        <label for="history-period">Time range</label>
        <select id="history-period">
          <option value="600">Last 10 minutes</option>
          <option value="1800">Last 30 minutes</option>
          <option value="3600">Last hour</option>
          <option value="10800">Last 3 hours</option>
          <option value="21600">Last 6 hours</option>
          <option value="43200">Last 12 hours</option>
          <option value="86400">Last 24 hours</option>
          <option value="259200">Last 3 days</option>
          <option value="604800">Last 7 days</option>
          <option value="0" selected>All history</option>
        </select>
      </div>
      <div class="chart-zoom" aria-label="Chart zoom">
        <button id="zoom-in" type="button" disabled>Zoom in</button>
        <button id="zoom-out" type="button" disabled>Zoom out</button>
        <button id="zoom-reset" type="button" disabled>Reset zoom</button>
      </div>
    </div>
    <p id="chart-note" class="muted" hidden></p>
    <div id="chart-plot" hidden>
      <canvas id="chart" role="img" aria-label="Temperature over time"></canvas>
      <div id="chart-selection" hidden></div>
    </div>
  </section>
  <section id="history" hidden>
    <h2>Readings</h2>
    <p id="table-note" class="muted" hidden>No saved readings in this time range.</p>
    <div class="reading-table-scroll"><table id="reading-table">
      <thead><tr><th scope="col">Local time</th><th scope="col">Temperature</th>
        <th id="humidity-column" scope="col" hidden>Humidity</th>
        <th id="pressure-column" scope="col" hidden>Pressure</th><th scope="col">Battery</th>
        <th id="ble-rssi-column" scope="col" hidden>BLE signal strength</th>
        <th id="wifi-rssi-column" scope="col" hidden>Wi-Fi signal strength</th></tr></thead>
      <tbody id="rows"></tbody>
    </table></div>
    <div class="controls" id="page-controls">
      <button id="newer" type="button">Newer</button>
      <span id="range"></span>
      <button id="older" type="button">Older</button>
    </div>
    <form id="clear-history" method="post" action="/history/clear">
      <input id="history-csrf" type="hidden" name="csrf">
      <button id="clear-history-button" disabled>Clear history</button>
    </form>
  </section>
</main>
<script>
  const element = id => document.getElementById(id);
  const invalid = -32768;
  const formatTemperature = value => value === invalid ? 'Probe unavailable' : (value / 100).toFixed(2) + ' °C';
  const formatBattery = (millivolts, percent) => Number.isInteger(percent) && percent >= 0
    ? percent + '%' : millivolts ? (millivolts / 1000).toFixed(2) + ' V' : '—';
  const validHumidity = (value, max) => Number.isInteger(value) && value >= 0 && value <= max;
  const historyHumidity = row => validHumidity(row[6], 10000) ? row[6] / 100
    : validHumidity(row[3], 100) ? row[3] : null;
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
  let showHumidity = false;
  let showPressure = false;
  let showBleSignal = false;
  let showWifiSignal = false;
  let visibleRows = [];
  let zoomedRange = null;
  let chartPlot = null;
  let drag = null;
  let loadedHistoryVersion = null;

  function selectedRange() {
    const seconds = Number(element('history-period').value);
    if (seconds) {
      const end = Math.floor(Date.now() / 1000);
      return {start: end - seconds, end};
    }
    for (let index = rows.length - 1; index >= 0; index--) {
      if (rows[index][0]) {
        const start = rows[index][0];
        const end = rows[0][0];
        return start === end ? {start: start - sampleInterval / 2, end: end + sampleInterval / 2} : {start, end};
      }
    }
    return null;
  }

  function selectedMetric() {
    switch (element('history-metric').value) {
      case 'humidity':
        return {name: 'Humidity', unit: '% RH', digits: 1, step: 1, percent: true,
                read: historyHumidity};
      case 'pressure':
        return {name: 'Pressure', unit: 'hPa', digits: 1, step: 0.1,
                read: row => row[5] > 0 ? row[5] / 10 : null};
      case 'ble-rssi':
        return {name: 'BLE signal strength', unit: 'dBm', digits: 0, step: 1,
                read: row => row[7] ?? null};
      case 'wifi-rssi':
        return {name: 'Wi-Fi signal strength', unit: 'dBm', digits: 0, step: 1,
                read: row => row[8] ?? null};
      case 'battery':
        return showHumidity
          ? {name: 'Battery', unit: '%', digits: 1, step: 1, percent: true,
             read: row => row[4] >= 0 ? row[4] : null}
          : {name: 'Battery voltage', unit: 'V', digits: 2, step: 0.05,
             read: row => row[2] ? row[2] / 1000 : null};
      default:
        return {name: 'Temperature', unit: '°C', digits: 1, step: 0.5,
                read: row => row[1] !== invalid ? row[1] / 100 : null};
    }
  }

  function drawChart(range) {
    const canvas = element('chart');
    const note = element('chart-note');
    const metric = selectedMetric();
    const points = visibleRows.filter(row => row[0]).reverse().map(row => [row[0], metric.read(row)]);
    const valid = points.filter(point => point[1] !== null);
    chartPlot = null;
    note.hidden = valid.length > 0;
    element('chart-plot').hidden = valid.length === 0;
    if (!range || valid.length === 0) {
      note.textContent = rows.length ? 'No dated ' + metric.name.toLowerCase() + ' readings in this time range.'
                                    : 'No readings recorded yet.';
      return;
    }
    canvas.setAttribute('aria-label', metric.name + ' over time (' + metric.unit + ')');
    const width = canvas.clientWidth;
    const height = canvas.clientHeight;
    const ratio = window.devicePixelRatio || 1;
    canvas.width = width * ratio;
    canvas.height = height * ratio;
    const ctx = canvas.getContext('2d');
    ctx.scale(ratio, ratio);
    const bounds = {left: 52, right: width - 9, top: 14, bottom: height - 33};
    const {start, end} = range;
    chartPlot = {...bounds, start, end};
    const values = valid.map(point => point[1]);
    const floor = Math.floor(Math.min(...values) / metric.step) * metric.step;
    const ceiling = Math.ceil(Math.max(...values) / metric.step) * metric.step;
    const span = Math.max(4 * metric.step, ceiling - floor);
    const bottom = (floor + ceiling - span) / 2;
    const lowest = metric.percent ? Math.max(0, Math.min(bottom, 100 - span)) : bottom;
    const x = time => bounds.left + (time - start) / (end - start) * (bounds.right - bounds.left);
    const y = value => bounds.bottom - (value - lowest) / span * (bounds.bottom - bounds.top);
    ctx.font = '12px system-ui, sans-serif';
    ctx.fillStyle = '#4a6053';
    ctx.textAlign = 'right';
    ctx.textBaseline = 'middle';
    ctx.strokeStyle = '#d5dfd4';
    for (let tick = 0; tick <= 4; tick++) {
      const value = lowest + span * tick / 4;
      ctx.fillText(value.toFixed(metric.digits), bounds.left - 7, y(value));
      ctx.beginPath();
      ctx.moveTo(bounds.left, y(value));
      ctx.lineTo(bounds.right, y(value));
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
    const maxGap = showPressure ? 3 * 3600 : 3 * sampleInterval;
    let previous = null;
    for (const point of points) {
      if (point[1] === null) {
        previous = null;
        continue;
      }
      const px = x(point[0]);
      const py = y(point[1]);
      ctx.beginPath();
      if (previous && point[0] - previous[0] <= maxGap) {
        ctx.moveTo(x(previous[0]), y(previous[1]));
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
    element('reading-table').hidden = visibleRows.length === 0;
    element('page-controls').hidden = visibleRows.length === 0;
    element('table-note').hidden = visibleRows.length > 0;
    currentPage = Math.min(currentPage, Math.max(Math.ceil(visibleRows.length / pageSize) - 1, 0));
    const offset = currentPage * pageSize;
    const body = element('rows');
    body.replaceChildren();
    for (const reading of visibleRows.slice(offset, offset + pageSize)) {
      const [timestamp, probe, battery, , batteryPercent, pressure, , bleRssi, wifiRssi] = reading;
      const row = body.insertRow();
      row.insertCell().textContent = timestamp ? formatTimestamp(timestamp, localDate) : 'Time unavailable';
      row.insertCell().textContent = formatTemperature(probe);
      if (showHumidity) {
        const humidity = historyHumidity(reading);
        row.insertCell().textContent = humidity === null ? '—' : humidity.toFixed(1) + '% RH';
      }
      if (showPressure) row.insertCell().textContent = pressure > 0 ? (pressure / 10).toFixed(1) + ' hPa' : '—';
      row.insertCell().textContent = formatBattery(battery, batteryPercent);
      if (showBleSignal) row.insertCell().textContent = Number.isInteger(bleRssi) ? bleRssi + ' dBm' : '—';
      if (showWifiSignal) row.insertCell().textContent = Number.isInteger(wifiRssi) ? wifiRssi + ' dBm' : '—';
    }
    element('range').textContent = (offset + 1) + '–' + Math.min(offset + pageSize, visibleRows.length) + ' of ' + visibleRows.length;
    element('newer').disabled = offset === 0;
    element('older').disabled = offset + pageSize >= visibleRows.length;
  }

  const minimumZoom = () => Math.min(60, sampleInterval);

  function renderHistory() {
    const range = zoomedRange || selectedRange();
    const filtered = zoomedRange || Number(element('history-period').value) > 0;
    visibleRows = filtered ? rows.filter(row => range && row[0] && row[0] >= range.start && row[0] <= range.end) : rows;
    drawChart(range);
    showTable();
    element('zoom-in').disabled = !chartPlot || range.end - range.start <= minimumZoom();
    element('zoom-out').disabled = !zoomedRange;
    element('zoom-reset').disabled = !zoomedRange;
  }

  function setZoom(start, end) {
    const base = selectedRange();
    if (!base) return;
    const span = Math.max(minimumZoom(), end - start);
    if (span >= base.end - base.start) {
      zoomedRange = null;
    } else {
      const left = Math.max(base.start, Math.min((start + end - span) / 2, base.end - span));
      zoomedRange = {start: left, end: left + span};
    }
    currentPage = 0;
    renderHistory();
  }

  function zoomBy(factor) {
    const range = zoomedRange || selectedRange();
    if (!range) return;
    const center = (range.start + range.end) / 2;
    const radius = (range.end - range.start) * factor / 2;
    setZoom(center - radius, center + radius);
  }

  const canvas = element('chart');
  const selection = element('chart-selection');
  const canvasX = event => event.clientX - canvas.getBoundingClientRect().left;

  canvas.onpointerdown = event => {
    if (!chartPlot || event.button !== 0 || !event.isPrimary) return;
    const x = canvasX(event);
    const y = event.clientY - canvas.getBoundingClientRect().top;
    if (x < chartPlot.left || x > chartPlot.right || y < chartPlot.top || y > chartPlot.bottom) return;
    drag = {pointer: event.pointerId, anchor: x, plot: chartPlot};
    canvas.setPointerCapture(event.pointerId);
  };
  canvas.onpointermove = event => {
    if (!drag || drag.pointer !== event.pointerId) return;
    const x = Math.max(drag.plot.left, Math.min(canvasX(event), drag.plot.right));
    selection.style.left = Math.min(drag.anchor, x) + 'px';
    const width = Math.abs(x - drag.anchor);
    selection.style.width = width + 'px';
    selection.hidden = width < 8;
  };
  canvas.onpointerup = event => {
    if (!drag || drag.pointer !== event.pointerId) return;
    const {anchor, plot} = drag;
    drag = null;
    selection.hidden = true;
    const x = Math.max(plot.left, Math.min(canvasX(event), plot.right));
    if (Math.abs(x - anchor) < 8) return;
    const time = pixel => plot.start + (pixel - plot.left) * (plot.end - plot.start) / (plot.right - plot.left);
    setZoom(time(Math.min(anchor, x)), time(Math.max(anchor, x)));
  };
  canvas.onpointercancel = event => {
    if (drag && drag.pointer === event.pointerId) {
      drag = null;
      selection.hidden = true;
    }
  };

  async function requestReadings(path) {
    const controller = new AbortController();
    const timeout = setTimeout(() => controller.abort(), 15000);
    try {
      const response = await fetch(path, {cache: 'no-store', signal: controller.signal});
      if (!response.ok) throw new Error('Readings request failed');
      return {data: await response.json(), headers: response.headers};
    } finally {
      clearTimeout(timeout);
    }
  }

  const historyVersion = data => data.historyVersion + ':' + data.clock;

  async function refresh() {
    try {
      const needsInitialHistory = loadedHistoryVersion === null;
      let response = await requestReadings(needsInitialHistory ? '/api/history' : '/api/status');
      let data = response.data;
      const historyChanged = historyVersion(data) !== loadedHistoryVersion;
      if (historyChanged) {
        if (!needsInitialHistory) {
          response = await requestReadings('/api/history');
          data = response.data;
        }
        const historyToken = response.headers.get('X-CSRF-Token');
        element('history-csrf').value = historyToken || '';
        element('clear-history-button').disabled = !historyToken;
        rows = data.rows.reverse().sort((a, b) => b[0] - a[0]);
        loadedHistoryVersion = historyVersion(data);
      }
      const intervalChanged = sampleInterval !== data.interval;
      sampleInterval = data.interval;
      element('temperature').textContent = data.latest === null ? '—' : formatTemperature(data.latest);
      showPressure = data.zigbee === true;
      showBleSignal = data.bluetooth === true;
      showWifiSignal = data.wifiRssiHistory === true;
      const zigbeeSerial = data.zigbeeSerial === true;
      showHumidity = showBleSignal || showPressure || zigbeeSerial;
      element('ble-rssi-option').hidden = !showBleSignal;
      element('ble-rssi-option').disabled = !showBleSignal;
      element('ble-rssi-column').hidden = !showBleSignal;
      element('wifi-rssi-option').hidden = !showWifiSignal;
      element('wifi-rssi-option').disabled = !showWifiSignal;
      element('wifi-rssi-column').hidden = !showWifiSignal;
      element('humidity-option').disabled = !showHumidity;
      element('pressure-option').hidden = !showPressure;
      element('pressure-option').disabled = !showPressure;
      element('battery-option').textContent = showHumidity ? 'Battery (%)' : 'Battery voltage (V)';
      element('humidity-line').hidden = !showHumidity;
      element('humidity-column').hidden = !showHumidity;
      element('humidity').textContent = validHumidity(data.humidity, 10000)
        ? (data.humidity / 100).toFixed(1) + '% RH' : '—';
      element('pressure-line').hidden = !showPressure;
      element('pressure-column').hidden = !showPressure;
      element('pressure').textContent = data.pressure > 0 ? (data.pressure / 10).toFixed(1) + ' hPa' : '—';
      const link = element('zigbee-link');
      link.hidden = !(showPressure || zigbeeSerial) || data.reportAge < 0;
      if (!link.hidden) {
        const time = Math.floor(Date.now() / 1000) - data.reportAge;
        link.textContent = 'Last report ' + formatTimestamp(time, localDate)
          + (data.lqi >= 0 ? ' · Zigbee LQI ' + data.lqi : '');
      }
      element('battery').textContent = formatBattery(data.batteryMv, data.batteryPercent);
      const status = [data.sensor];
      if (data.alarm) status.push(data.alarm);
      if (!data.storage) status.push('History storage unavailable');
      if (!data.clock) status.push('Waiting for network time');
      element('status').textContent = status.join(' · ');
      const rollingTimeRange = !zoomedRange && Number(element('history-period').value) > 0;
      if (historyChanged || intervalChanged || rollingTimeRange) renderHistory();
    } catch (error) {
      element('status').textContent = 'Could not load readings. Retrying…';
    } finally {
      setTimeout(refresh, 2000);
    }
  }

  element('newer').onclick = () => { currentPage--; showTable(); };
  element('older').onclick = () => { currentPage++; showTable(); };
  element('clear-history').onsubmit = () => window.confirm('Permanently clear all saved readings?');
  element('history-metric').onchange = renderHistory;
  element('history-period').onchange = element('zoom-reset').onclick = () => {
    zoomedRange = null;
    currentPage = 0;
    renderHistory();
  };
  element('zoom-in').onclick = () => zoomBy(0.5);
  element('zoom-out').onclick = () => zoomBy(2);
  window.addEventListener('resize', renderHistory);
  refresh();
</script></body></html>
)HTML";

String settingsPage(const String& csrf, const char* ssid, bool wifiPasswordSaved,
                    const char* pushToken, const char* pushUser, int16_t lowerLimit, int16_t upperLimit,
                    bool lowerAlert, bool upperAlert, bool offlineAlert, const String& pushStatus,
                    uint16_t interval, bool paired,
                    const char* pairingStatus, const TemperatureLedSettings* temperatureLed,
                    const String& bluetooth) {
  const String field = String(F("<input type=\"hidden\" name=\"csrf\" value=\"")) + csrf + F("\">");
  String page;
  page.reserve(temperatureLed ? 7500 + bluetooth.length() : 6500);
  const bool useBluetooth = !bluetooth.isEmpty();
#ifdef GREENHOUSE_LOCAL_PROBE
  constexpr bool useLocalProbe = true;
#else
  constexpr bool useLocalProbe = false;
#endif
#ifdef GREENHOUSE_ZIGBEE_SENSOR
  constexpr bool useZigbee = true;
#else
  constexpr bool useZigbee = false;
#endif
#ifdef GREENHOUSE_UART_ZIGBEE
  constexpr bool useZigbeeSerial = true;
#else
  constexpr bool useZigbeeSerial = false;
#endif
  page += FPSTR(Head);
  page += F("<header><nav><strong>Greenhouse</strong><a href=\"/history\">History</a></nav></header>"
            "<main><h1>Settings</h1>");
#ifdef GREENHOUSE_LILYGO_OTA
  page += F("<p><a href=\"/firmware\">Firmware update</a></p>");
#endif
#ifdef GREENHOUSE_FIXED_WIFI
  page += F("<section><h2>Home Wi-Fi</h2><p>");
  page += escapeHtml(ssid);
  page += F("</p><p>Wi-Fi settings are set in firmware.</p></section>");
#else
  page += F("<section><h2>Home Wi-Fi</h2>"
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
            "<section><h2>Setup Wi-Fi</h2><p class=\"muted\">");
  page += useLocalProbe ? F("This password is for the TTGO sensor's setup network.")
        : useZigbee ? F("This password is for the FireBeetle setup network.")
        : useZigbeeSerial ? F("This password is for the proxy setup network.")
        : useBluetooth ? F("This password is for the CYD's setup network.")
                       : F("The proxy and paired sensor use this password for their setup networks. "
                           "The sensor applies it on its next successful poll.");
  page += F("</p><form method=\"post\" action=\"/settings/setup-wifi\">");
  page += field;
  page += F("<label for=\"setupPassword\">Setup Wi-Fi password</label>"
            "<input id=\"setupPassword\" name=\"setupPassword\" type=\"password\" minlength=\"8\" maxlength=\"32\" "
            "required autocomplete=\"new-password\"><button>Save setup Wi-Fi password</button></form></section>");
#endif
  if (useLocalProbe) {
    page += F("<section><h2>Sampling</h2><p class=\"muted\">Choose how often the TTGO reads the DS18B20 "
              "and saves a history entry.</p>");
  } else if (useZigbeeSerial) {
    page += F("<section><h2>FireBeetle Zigbee link</h2>"
              "<p>Use the FireBeetle BOOT button or its USB serial command to pair the thermometer.</p>"
              "</section><section><h2>History interval</h2><p class=\"muted\">Choose the minimum interval "
              "between saved Zigbee reports.</p>");
  } else if (useZigbee) {
    page += F("<section><h2>Aqara Zigbee sensor</h2><p role=\"status\">");
    page += escapeHtml(pairingStatus);
    page += F("</p><p>Open pairing, then hold the sensor button for about five seconds until the blue LED flashes. "
              "Give the button a short press if the sensor falls asleep before pairing finishes.</p>"
              "<form method=\"post\" action=\"/settings/zigbee\">");
    page += field;
    page += F("<button>Open pairing for two minutes</button></form></section>"
              "<section><h2>History interval</h2><p class=\"muted\">Set the minimum time between saved readings. "
              "The Aqara sends measurements on its own schedule.</p>");
  } else if (useBluetooth) {
    page += bluetooth;
    page += F("<section><h2>History interval</h2><p class=\"muted\">Choose how often the CYD saves the latest reading. "
              "The monitor broadcasts on its own schedule.</p>");
  } else {
    page += F("<section><h2>Sensor pairing</h2><p class=\"muted\">");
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
              "after its next acknowledged reading.</p>");
  }
  page += F("<form method=\"post\" action=\"/settings/sampling\">");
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
              "The LED flashes while the temperature is outside the configured limits.</p>"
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
  page += (useZigbee || useZigbeeSerial) ? F("> Alert after three hours without a Zigbee temperature</label>")
        : useBluetooth ? F("> Alert after five minutes without a Bluetooth temperature</label>")
                       : F("> Alert after three sampling intervals without readings</label>");
  page += F("<button>Save Pushover</button></form>"
            "<form method=\"post\" action=\"/settings/test\">");
  page += field;
  page += F("<button>Send test notification</button></form><p role=\"status\">");
  page += escapeHtml(pushStatus);
  page += F("</p><p><a href=\"/settings\">Refresh notification status</a></p></section>");
#ifndef GREENHOUSE_DISABLE_WEB_LOGIN
  if (!useZigbee) {
    page += F("<section><h2>Login</h2><p>Use 8 to 64 printable characters. Enter <code>admin</code> "
              "to restore the default web password.</p>");
    page += gh::passwordForm("/settings/password", csrf);
    page += F("</section>");
  }
#endif
  page += F("</main>"
            "<script>"
            "document.getElementById('show-push').onchange = e => {"
            "  for (const id of ['token', 'user']) document.getElementById(id).type = e.target.checked ? 'text' : 'password';"
            "};"
            "document.getElementById('generate-radio')?.addEventListener('click', () => {"
            "  const field = document.getElementById('radioPassword');"
            "  const alphabet = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_';"
            "  const bytes = crypto.getRandomValues(new Uint8Array(6));"
            "  field.value = Array.from(bytes, b => alphabet[b % alphabet.length]).join('');"
            "  field.type = 'text'; field.select();"
            "});"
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
