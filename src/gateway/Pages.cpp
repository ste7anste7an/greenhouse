#include "Pages.h"
#include "GreenhouseWeb.h"
#include "WifiSelector.h"
#if defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
#include "RemoteTunnel.h"
#endif
#ifdef GREENHOUSE_COMPRESSED_DASHBOARD
#include "CompressedDashboard.h"
#include <memory>
#include <rom/miniz.h>
#endif
#ifndef GREENHOUSE_DISABLE_WEB_LOGIN
#include "WebLogin.h"
#endif

namespace {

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

#ifndef GREENHOUSE_COMPRESSED_DASHBOARD
static const char Dashboard[] PROGMEM =
R"HTML(
<header><nav><strong>Greenhouse</strong><a href="/settings">Settings</a>
)HTML"
#ifdef GREENHOUSE_LORA_GATEWAY
R"HTML(<a href="/lora">LoRa link</a><a href="/heaters">Heaters</a>)HTML"
#endif
R"HTML(</nav></header>
<main>
  <section aria-label="Latest reading">
    <h1>Latest temperature</h1>
    <div id="temperature">—</div>
    <p id="humidity-line" hidden>Relative humidity <span id="humidity">—</span></p>
    <p id="pressure-line" hidden>Atmospheric pressure <span id="pressure">—</span></p>
    <p class="muted">Sensor battery <span id="battery">—</span></p>
    <p id="zigbee-link" class="muted" hidden></p>
    <p id="status" class="muted" role="status">Loading readings…</p>
)HTML"
#ifdef GREENHOUSE_LORA_GATEWAY
R"HTML(    <p id="heater-states">Last heater commands · Heater 1: — · Heater 2: —</p>
)HTML"
#endif
R"HTML(
  </section>
  <section>
    <h2>History chart</h2>
)HTML"
#ifdef GREENHOUSE_LORA_GATEWAY
R"HTML(    <div class="chart-controls">
      <button id="load-all-history" type="button">Load all history</button>
      <span id="history-load-status" class="muted" role="status">Loading recent readings…</span>
    </div>
)HTML"
#endif
#if defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
R"HTML(    <div id="cloud-history" hidden>
      <button id="sync-cloud" type="button">Sync to Supabase</button>
      <a id="grafana-dashboard">Grafana dashboard</a>
      <p id="sync-cloud-status" class="muted" role="status" hidden></p>
    </div>
)HTML"
#endif
R"HTML(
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
)HTML"
#ifdef GREENHOUSE_LORA_GATEWAY
R"HTML(          <option value="heater1">Heater 1 ON/OFF</option>
          <option value="heater2">Heater 2 ON/OFF</option>
)HTML"
#endif
R"HTML(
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
    <h2 id="history-title">Readings</h2>
    <p id="table-note" class="muted" hidden>No saved readings in this time range.</p>
    <div class="reading-table-scroll"><table id="reading-table">
      <thead><tr><th scope="col">Local time</th><th scope="col">Temperature</th>
        <th id="humidity-column" scope="col" hidden>Humidity</th>
        <th id="pressure-column" scope="col" hidden>Pressure</th><th id="battery-column" scope="col">Battery</th>
        <th id="ble-rssi-column" scope="col" hidden>BLE signal strength</th>
        <th id="wifi-rssi-column" scope="col" hidden>Wi-Fi signal strength</th>
)HTML"
#ifdef GREENHOUSE_LORA_GATEWAY
R"HTML(        <th id="heater-lora-column" scope="col" hidden>LoRa uplink RSSI</th>
        <th id="heater-1-column" scope="col">Heater 1</th><th id="heater-2-column" scope="col">Heater 2</th>
)HTML"
#endif
R"HTML(      </tr></thead>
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
  const loadAllHistory = element('load-all-history');
  const historyLoadStatus = element('history-load-status');
  if (loadAllHistory) element('history-period').querySelector('[value="0"]').textContent = 'All loaded records';
  const fullHistoryPath = '/api/history';
  const initialHistoryPath = loadAllHistory ? '/api/history/recent' : fullHistoryPath;
  let historyPath = initialHistoryPath;
  let loadedHistoryPath = null;
  let refreshTimer;
  let refreshing = false;
)HTML"
#ifdef GREENHOUSE_LORA_GATEWAY
R"HTML(
  const heaterNumber = () => Number(element('history-metric').value.slice(6)) || 0;
  const heaterOutput = (state, bit) => state & (bit << 2) ? state & bit ? 'ON' : 'OFF' : 'Unknown';
  const selectedRows = () => {
    const heater = heaterNumber();
    return rows.filter(row => heater ? Math.ceil(row[9] / 2) === heater : !row[9]);
  };
)HTML"
#else
R"HTML(  const selectedRows = () => rows;
)HTML"
#endif
R"HTML(

  function selectedRange() {
    const seconds = Number(element('history-period').value);
    if (seconds) {
      const end = Math.floor(Date.now() / 1000);
      return {start: end - seconds, end};
    }
    const readings = selectedRows();
    for (let index = readings.length - 1; index >= 0; index--) {
      if (readings[index][0]) {
        const start = readings[index][0];
        const end = readings[0][9] ? Math.max(readings[0][0], Math.floor(Date.now() / 1000)) : readings[0][0];
        return start === end ? {start: start - sampleInterval / 2, end: end + sampleInterval / 2} : {start, end};
      }
    }
    return null;
  }

  function selectedMetric() {
)HTML"
#ifdef GREENHOUSE_LORA_GATEWAY
R"HTML(    const heater = heaterNumber();
    if (heater) return {name: 'Heater ' + heater, unit: 'state', step: 1, binary: true, read: row => row[9] % 2};
)HTML"
#endif
R"HTML(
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
)HTML"
#ifdef GREENHOUSE_LORA_GATEWAY
R"HTML(    if (metric.binary && range) {
      const before = selectedRows().find(row => row[0] && row[0] < range.start);
      if (before) points.unshift([range.start, metric.read(before)]);
      if (points.length) points.push([range.end, points[points.length - 1][1]]);
    }
)HTML"
#endif
R"HTML(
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
    const span = metric.binary ? 1 : Math.max(4 * metric.step, ceiling - floor);
    const bottom = (floor + ceiling - span) / 2;
    const lowest = metric.binary ? 0 : metric.percent ? Math.max(0, Math.min(bottom, 100 - span)) : bottom;
    const x = time => bounds.left + (time - start) / (end - start) * (bounds.right - bounds.left);
    const y = value => bounds.bottom - (value - lowest) / span * (bounds.bottom - bounds.top);
    ctx.font = '12px system-ui, sans-serif';
    ctx.fillStyle = '#4a6053';
    ctx.textAlign = 'right';
    ctx.textBaseline = 'middle';
    ctx.strokeStyle = '#d5dfd4';
    const ticks = metric.binary ? 1 : 4;
    for (let tick = 0; tick <= ticks; tick++) {
      const value = lowest + span * tick / ticks;
      ctx.fillText(metric.binary ? (tick ? 'ON' : 'OFF') : value.toFixed(metric.digits), bounds.left - 7, y(value));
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
      if (previous && (metric.binary || point[0] - previous[0] <= maxGap)) {
        ctx.moveTo(x(previous[0]), y(previous[1]));
        if (metric.binary) ctx.lineTo(px, y(previous[1]));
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
)HTML"
#ifdef GREENHOUSE_LORA_GATEWAY
R"HTML(    const heater = heaterNumber();
    element('history-title').textContent = heater ? 'Heater ' + heater + ' events' : 'Readings';
    element('battery-column').textContent = heater ? 'Command' : 'Battery';
    element('heater-lora-column').hidden = !heater;
    element('heater-1-column').hidden = Boolean(heater);
    element('heater-2-column').hidden = Boolean(heater);
    element('wifi-rssi-column').hidden = heater || !showWifiSignal;
)HTML"
#endif
R"HTML(    element('history').hidden = selectedRows().length === 0;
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
)HTML"
#ifdef GREENHOUSE_LORA_GATEWAY
R"HTML(      if (heater) {
        row.insertCell().textContent = (reading[9] % 2 ? 'ON' : 'OFF') + ' · ' + ['Temperature', 'Greenhouse page', 'House page'][reading[10]];
        row.insertCell().textContent = bleRssi ? bleRssi + ' dBm' : '—';
        row.insertCell().textContent = reading[11] + ' dBm';
        continue;
      }
)HTML"
#endif
R"HTML(
      row.insertCell().textContent = formatBattery(battery, batteryPercent);
      if (showBleSignal) row.insertCell().textContent = Number.isInteger(bleRssi) ? bleRssi + ' dBm' : '—';
      if (showWifiSignal) row.insertCell().textContent = Number.isInteger(wifiRssi) ? wifiRssi + ' dBm' : '—';
)HTML"
#ifdef GREENHOUSE_LORA_GATEWAY
R"HTML(      row.insertCell().textContent = heaterOutput(reading[10], 1);
      row.insertCell().textContent = heaterOutput(reading[10], 2);
)HTML"
#endif
R"HTML(
    }
    element('range').textContent = (offset + 1) + '–' + Math.min(offset + pageSize, visibleRows.length) + ' of ' + visibleRows.length;
    element('newer').disabled = offset === 0;
    element('older').disabled = offset + pageSize >= visibleRows.length;
  }

  const minimumZoom = () => Math.min(60, sampleInterval);

  function renderHistory() {
    const range = zoomedRange || selectedRange();
    const filtered = zoomedRange || Number(element('history-period').value) > 0;
    const readings = selectedRows();
    visibleRows = filtered ? readings.filter(row => range && row[0] && row[0] >= range.start && row[0] <= range.end) : readings;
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
    if (refreshing) return;
    clearTimeout(refreshTimer);
    refreshing = true;
    const requestedHistoryPath = historyPath;
    const loadHistory = loadedHistoryPath !== requestedHistoryPath;
    try {
      let response = await requestReadings(loadHistory ? requestedHistoryPath : '/api/status');
      let data = response.data;
      const historyChanged = loadHistory || historyVersion(data) !== loadedHistoryVersion;
      if (historyChanged) {
        if (!loadHistory) {
          response = await requestReadings(requestedHistoryPath);
          data = response.data;
        }
        const historyToken = response.headers.get('X-CSRF-Token');
        element('history-csrf').value = historyToken || '';
        element('clear-history-button').disabled = !historyToken;
        rows = data.rows.reverse().sort((a, b) => b[0] - a[0]);
        loadedHistoryVersion = historyVersion(data);
        loadedHistoryPath = requestedHistoryPath;
        if (loadAllHistory && historyPath === requestedHistoryPath) {
          const full = loadedHistoryPath === fullHistoryPath;
          loadAllHistory.hidden = full;
          historyLoadStatus.textContent = full ? 'All history loaded (' + rows.length + ' records)'
            : 'Showing ' + rows.length + ' recent records';
        }
      }
      const intervalChanged = sampleInterval !== data.interval;
      sampleInterval = data.interval;
      element('temperature').textContent = data.latest === null ? '—' : formatTemperature(data.latest);
)HTML"
#ifdef GREENHOUSE_LORA_GATEWAY
R"HTML(      element('heater-states').textContent = 'Last heater commands · Heater 1: ' + heaterOutput(data.heaterState, 1)
        + ' · Heater 2: ' + heaterOutput(data.heaterState, 2);
)HTML"
#endif
R"HTML(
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
      if (showBleSignal) element('battery').parentElement.hidden = element('battery').textContent === '—';
      const status = [data.sensor];
      if (data.alarm) status.push(data.alarm);
      if (!data.storage) status.push('History storage unavailable');
      if (!data.clock) status.push('Waiting for network time');
      element('status').textContent = status.join(' · ');
      const rollingTimeRange = !zoomedRange && Number(element('history-period').value) > 0;
      if (historyChanged || intervalChanged || rollingTimeRange) renderHistory();
    } catch (error) {
      if (loadAllHistory && loadHistory && requestedHistoryPath === fullHistoryPath) {
        historyPath = initialHistoryPath;
        loadAllHistory.disabled = false;
        historyLoadStatus.textContent = 'Could not load all history. Try again.';
      } else {
        element('status').textContent = 'Could not load readings. Retrying…';
      }
    } finally {
      refreshing = false;
      refreshTimer = setTimeout(refresh, historyPath !== requestedHistoryPath ? 0 : 2000);
    }
  }

  if (loadAllHistory) {
    loadAllHistory.onclick = () => {
      loadAllHistory.disabled = true;
      historyLoadStatus.textContent = 'Loading all history…';
      historyPath = fullHistoryPath;
      refresh();
    };
  }
  element('newer').onclick = () => { currentPage--; showTable(); };
  element('older').onclick = () => { currentPage++; showTable(); };
  element('clear-history').onsubmit = () => window.confirm('Permanently clear all saved readings?');
  element('history-metric').onchange = element('history-period').onchange = element('zoom-reset').onclick = () => {
    zoomedRange = null;
    currentPage = 0;
    renderHistory();
  };
  element('zoom-in').onclick = () => zoomBy(0.5);
  element('zoom-out').onclick = () => zoomBy(2);
  window.addEventListener('resize', renderHistory);
)HTML"
#if defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
R"HTML(  const cloudOrigin = element('cloud-config')?.dataset.origin;
  if (cloudOrigin) {
    const syncUrl = new URL('/cloud/sync', cloudOrigin);
    const syncButton = element('sync-cloud');
    const syncStatus = element('sync-cloud-status');
    element('grafana-dashboard').href = new URL('/analytics/d/greenhouse-overview', cloudOrigin);
    element('cloud-history').hidden = false;
    syncButton.onclick = async () => {
      if (location.origin !== syncUrl.origin) {
        window.open(syncUrl.href, '_blank', 'noopener');
        return;
      }
      syncButton.disabled = true;
      syncStatus.hidden = false;
      syncStatus.textContent = 'Requesting sync…';
      try {
        const response = await fetch(syncUrl, {method: 'POST', headers: {Accept: 'application/json'}});
        if (!response.ok) throw new Error('Sync request failed');
        syncStatus.textContent = (await response.json()).message;
      } catch {
        syncStatus.textContent = 'Could not start sync. Try again.';
      } finally {
        syncButton.disabled = false;
      }
    };
  }
)HTML"
#endif
R"HTML(
  refresh();
</script></body></html>
)HTML";
#endif

String settingsPage(const String& csrf, const char* ssid, bool wifiPasswordSaved,
                    const char* pushToken, const char* pushUser, int16_t lowerLimit, int16_t upperLimit,
                    bool lowerAlert, bool upperAlert, bool offlineAlert, const String& pushStatus,
                    uint16_t interval, bool paired,
                    const char* pairingStatus, const TemperatureLedSettings* temperatureLed,
                    const String& bluetooth
#if defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
                    , bool backlightOnKey, const KeepAliveLedSettings& keepAliveLed
#endif
                    ) {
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
#ifdef GREENHOUSE_LORA_GATEWAY
  constexpr bool useLora = true;
#else
  constexpr bool useLora = false;
#endif
#ifdef GREENHOUSE_UART_ZIGBEE
  constexpr bool useZigbeeSerial = true;
#else
  constexpr bool useZigbeeSerial = false;
#endif
  gh::appendPageHead(page, F("Greenhouse"));
  page += F("<header><nav><strong>Greenhouse</strong><a href=\"/history\">Dashboard</a></nav></header>"
            "<main><h1>Settings</h1>");
#ifdef GREENHOUSE_LILYGO_OTA
  page += F("<p><a href=\"/firmware\">Upload firmware file (LAN)</a></p>");
#endif
#ifdef GREENHOUSE_FIRMWARE_PULL
  page += F("<p><a href=\"/firmware/online\">Online firmware update</a></p>");
#endif
#if defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
  page += F("<section><h2>Display backlight</h2>"
            "<p class=\"muted\">In key mode, the display stays lit for 30 seconds after boot, a press of the lower BOOT button, "
            "or a firmware update. It stays lit throughout an update.</p>"
            "<form method=\"post\" action=\"/settings/sampling\">");
  page += field;
  page += F("<label for=\"backlightMode\">Backlight mode</label>"
            "<select id=\"backlightMode\" name=\"backlightMode\"><option value=\"always\"");
  if (!backlightOnKey) page += F(" selected");
  page += F(">Always on</option><option value=\"key\"");
  if (backlightOnKey) page += F(" selected");
  page += F(">On when key pressed</option></select><button>Save backlight</button></form></section>");

  page += F("<section><h2>Keep-alive LED</h2>"
            "<p class=\"muted\">Brightness 0 turns the LED off.</p>"
            "<form method=\"post\" action=\"/settings/sampling\">");
  page += field;
  page += F("<label for=\"keepAliveInterval\">Pulse interval (seconds)</label>"
            "<input id=\"keepAliveInterval\" name=\"keepAliveInterval\" type=\"number\" min=\"1\" max=\"");
  page += String(KeepAliveLedSettings::MaxInterval);
  page += F("\" required value=\"");
  page += String(keepAliveLed.intervalSeconds);
  page += F("\"><label for=\"keepAliveBrightness\">Peak brightness (0–255)</label>"
            "<input id=\"keepAliveBrightness\" name=\"keepAliveBrightness\" type=\"number\" min=\"0\" max=\"255\" required value=\"");
  page += String(keepAliveLed.brightness);
  page += F("\"><button>Save LED settings</button></form>"
            "<form method=\"post\" action=\"/settings/sampling\">");
  page += field;
  page += F("<button name=\"keepAliveMode\" value=\"on\"");
  if (keepAliveLed.mode == KeepAliveLedMode::On) page += F(" disabled");
  page += F(">LED on</button> <button name=\"keepAliveMode\" value=\"off\"");
  if (keepAliveLed.mode == KeepAliveLedMode::Off) page += F(" disabled");
  page += F(">LED off</button> <button name=\"keepAliveMode\" value=\"pulse\"");
  if (keepAliveLed.mode == KeepAliveLedMode::Pulse) page += F(" disabled");
  page += F(">Resume pulse</button></form></section>");
#endif
#ifdef GREENHOUSE_FIXED_WIFI
  page += F("<section><h2>Home Wi-Fi</h2><p>");
  page += escapeHtml(ssid);
  page += F("</p><p>Wi-Fi settings are set in firmware.</p></section>");
#elif defined(GREENHOUSE_TTGO_LORA) && defined(GREENHOUSE_LORA_GATEWAY)
  gh::appendWifiSettings(page, F("/settings/wifi"), csrf, ssid, wifiPasswordSaved);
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
  page += F("> Open network</label><button>Save Wi-Fi</button></form></section>");
  page += F("<section><h2>Setup Wi-Fi</h2><p class=\"muted\">");
  page += useLocalProbe ? F("This password is for the TTGO sensor's setup network.")
        : useZigbee ? F("This password is for the FireBeetle setup network.")
        : (useZigbeeSerial || useLora) ? F("This password is for the proxy setup network.")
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
  } else if (useLora) {
    page += F("<section><h2>History interval</h2><p class=\"muted\">Set the minimum interval "
              "between saved LoRa reports. The relay sends every 30 seconds.</p>"
              "<p><a href=\"/lora\">View LoRa link and relay statistics</a></p>");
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
  page += F("<p class=\"muted\">Leave a field blank to keep its saved key.</p>"
            "<label for=\"token\">Application API token</label><input id=\"token\" name=\"token\" "
            "type=\"password\" maxlength=\"30\" autocomplete=\"new-password\">"
            "<label for=\"user\">User or group key</label><input id=\"user\" name=\"user\" "
            "type=\"password\" maxlength=\"30\" autocomplete=\"new-password\">"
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
#if !defined(GREENHOUSE_DISABLE_WEB_LOGIN) && !(defined(GREENHOUSE_LORA_GATEWAY) && defined(GREENHOUSE_FIRMWARE_PULL))
  if (!useZigbee) {
    page += F("<section><h2>Login</h2><p>Use 8 to 64 printable characters. Enter <code>admin</code> "
              "to restore the default web password.</p>");
    page += gh::passwordForm("/settings/password", csrf);
    page += F("</section>");
  }
#endif
  page += F("</main>"
            "<script>"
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
#ifdef GREENHOUSE_COMPRESSED_DASHBOARD
  struct DashboardBuffer {
    tinfl_decompressor inflater;
    uint8_t text[DashboardBlockSize];
  };
  std::unique_ptr<DashboardBuffer> buffer(new (std::nothrow) DashboardBuffer);
  if (!buffer) {
    web.send(503, "text/plain", "Dashboard temporarily unavailable.");
    return;
  }
#endif
  web.setContentLength(CONTENT_LENGTH_UNKNOWN);
  web.send(200, "text/html; charset=utf-8", "");
  web.sendContent_P(gh::PageStart);
  web.sendContent_P(PSTR("Greenhouse"));
  web.sendContent_P(gh::PageStyleAndBody);
#ifdef GREENHOUSE_COMPRESSED_DASHBOARD
  const uint8_t* source = CompressedDashboard;
  for (const size_t compressedSize : DashboardBlockLengths) {
    tinfl_init(&buffer->inflater);
    size_t input = compressedSize;
    size_t output = sizeof(buffer->text);
    const auto result = tinfl_decompress(&buffer->inflater, source, &input, buffer->text, buffer->text, &output,
                                         TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    if (result != TINFL_STATUS_DONE || input != compressedSize) {
      web.client().stop();
      return;
    }
    web.sendContent(reinterpret_cast<const char*>(buffer->text), output);
    source += compressedSize;
  }
#else
#if defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY)
  const String origin = gh::remoteDashboardOrigin();
  if (!origin.isEmpty()) {
    web.sendContent(String(F("<template id=\"cloud-config\" data-origin=\"")) +
                    escapeHtml(origin) + F("\"></template>"));
  }
#endif
  web.sendContent_P(Dashboard);
#endif
  web.sendContent("");
}
