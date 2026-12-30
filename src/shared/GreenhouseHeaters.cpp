#if defined(GREENHOUSE_RELAY_MAINTENANCE) || defined(GREENHOUSE_LORA_GATEWAY)

#include "GreenhouseHeaters.h"
#include "GreenhouseWeb.h"
#include <WebServer.h>
#include <errno.h>
#include <math.h>

const char* const gh::HeaterNames[] = {"Heater 1 on", "Heater 1 off", "Heater 2 on", "Heater 2 off"};

namespace {

using namespace gh;

bool parseCode(String text, HeaterCode& code) {
  text.trim();
  if (!text.length()) return true;
  if (text.startsWith("0x") || text.startsWith("0X")) text.remove(0, 2);
  const unsigned length = text.length();
  if (length < 1 || length > 8) return false;
  uint32_t value = 0;
  for (const char digit : text) {
    value <<= 4;
    if (digit >= '0' && digit <= '9') value |= digit - '0';
    else if (digit >= 'a' && digit <= 'f') value |= digit - 'a' + 10;
    else if (digit >= 'A' && digit <= 'F') value |= digit - 'A' + 10;
    else return false;
  }
  code.value = value;
  code.bits = length <= 3 ? 12 : 32;
  return code.bits == 32 || (code.value & 0x700) == 0x600;
}

bool parseTemperature(String text, int16_t& temperature) {
  text.trim();
  if (!text.length()) return true;
  if (text.length() > 8) return false;
  for (const char ch : text) {
    if ((ch < '0' || ch > '9') && ch != '-' && ch != '+' && ch != '.') return false;
  }
  char* end;
  errno = 0;
  const double value = strtod(text.c_str(), &end);
  if (end != text.c_str() + text.length() || errno || !isfinite(value) || value < -55 || value > 125) return false;
  const long scaled = lround(value * 100);
  if (fabs(value * 100 - scaled) > 0.0001) return false;
  temperature = static_cast<int16_t>(scaled);
  return true;
}

bool parseAction(const String& text, uint8_t& action) {
  if (text.length() != 1 || text[0] < '0' || text[0] > '0' + static_cast<int>(HeaterActionCount)) return false;
  action = text[0] - '0';
  return true;
}

template<typename Output>
void showActions(Output& web, const char* name, unsigned trigger, uint8_t selected) {
  char html[208];
  snprintf(html, sizeof(html), "<select name=\"%s%u\">", name, trigger);
  web.sendContent(html);
  for (unsigned i = 0; i <= HeaterActionCount; ++i) {
    snprintf(html, sizeof(html), "<option value=\"%u\"%s>%s</option>", i, i == selected ? " selected" : "",
             i ? HeaterNames[i - 1] : "No action");
    web.sendContent(html);
  }
  web.sendContent_P(PSTR("</select>"));
}

}  // namespace

bool gh::validHeaterConfig(const HeaterConfig& data) {
  if (!data.intervalMinutes || data.intervalMinutes > MaxHeaterIntervalMinutes) return false;
  for (const auto& code : data.codes) {
    if (code.bits == 32 || code.bits == 0) continue;
    if (code.bits != 12 || code.value > 0xfff || (code.value & 0x700) != 0x600) return false;
  }
  for (const auto& trigger : data.triggers) {
    if (trigger.temperature != InvalidTemperature && !validTemperature(trigger.temperature)) return false;
    for (const uint8_t action : {trigger.falling, trigger.rising}) {
      if (action > HeaterActionCount || (action && !data.codes[action - 1].bits)) return false;
    }
  }
  return true;
}

bool gh::readHeaterAction(WebServer& web, uint8_t& action) {
  if (parseAction(web.arg("action"), action) && action) return true;
  web.send(400, "text/plain", "Select one of the four heater actions.");
  return false;
}

bool gh::readHeaterForm(WebServer& web, HeaterConfig& next) {
  if (web.hasArg("interval")) {
    const String raw = web.arg("interval");
    const long minutes = raw.toInt();
    if (minutes < 1 || minutes > MaxHeaterIntervalMinutes || raw != String(minutes)) {
      web.send(400, "text/plain", "Use a whole-minute heater interval from 1 to 60.");
      return false;
    }
    next.intervalMinutes = minutes;
  }
  char name[16];
  for (unsigned i = 0; i < HeaterActionCount; ++i) {
    snprintf(name, sizeof(name), "code%u", i);
    if (!web.hasArg(name) || !parseCode(web.arg(name), next.codes[i])) {
      web.send(400, "text/plain", "Enter a captured hex code such as 0x3706CA91, or leave the field blank.");
      return false;
    }
  }
  for (unsigned i = 0; i < HeaterTriggerCount; ++i) {
    auto& trigger = next.triggers[i];
    snprintf(name, sizeof(name), "temp%u", i);
    if (!web.hasArg(name) || !parseTemperature(web.arg(name), trigger.temperature)) {
      web.send(400, "text/plain", "Enter a temperature from -55 to 125 °C with up to two decimals, or leave it blank.");
      return false;
    }
    snprintf(name, sizeof(name), "fall%u", i);
    if (!parseAction(web.arg(name), trigger.falling)) {
      web.send(400, "text/plain", "Choose a falling action for each trigger.");
      return false;
    }
    snprintf(name, sizeof(name), "rise%u", i);
    if (!parseAction(web.arg(name), trigger.rising)) {
      web.send(400, "text/plain", "Choose a rising action for each trigger.");
      return false;
    }
  }
  if (!validHeaterConfig(next)) {
    web.send(400, "text/plain", "Set a code for each selected action, or select No action.");
    return false;
  }
  return true;
}

void gh::sendHeaterJobAccepted(WebServer& web, uint32_t id) {
  char json[32];
  snprintf(json, sizeof(json), "{\"id\":%lu}", static_cast<unsigned long>(id));
  web.send(202, "application/json", json);
}

void gh::sendHeaterJobs(WebServer& web, const HeaterJob* jobs, unsigned count) {
  String json = "[";
  for (unsigned i = 0; i < count; ++i) {
    const auto& job = jobs[i];
    if (!job.id || job.progress == HeaterProgress::None) continue;
    const char* action = job.action && job.action <= HeaterActionCount ? HeaterNames[job.action - 1] : "Heater settings";
    char message[100];
    bool done = false;
    switch (job.progress) {
      case HeaterProgress::Queued:
        snprintf(message, sizeof(message), "%s queued for transmission.", action);
        break;
      case HeaterProgress::Sending:
        snprintf(message, sizeof(message), "%s: sending burst %u of %u.", action, job.burst, HeaterBurstCount);
        break;
      case HeaterProgress::Pausing:
        snprintf(message, sizeof(message), "%s: burst %u of %u sent. Waiting for the next burst.",
                 action, job.burst, HeaterBurstCount);
        break;
      case HeaterProgress::AwaitingRelay:
        snprintf(message, sizeof(message), "%s: waiting for the greenhouse relay reply window.", action);
        break;
      case HeaterProgress::RelayAccepted:
        snprintf(message, sizeof(message), "%s accepted by the relay. Waiting for RF completion.", action);
        break;
      case HeaterProgress::Sent:
        snprintf(message, sizeof(message), "%s sent. 3 bursts, 9 frames.", action);
        done = true;
        break;
      case HeaterProgress::Saved:
        strlcpy(message, "Heater settings saved on the greenhouse relay.", sizeof(message));
        done = true;
        break;
      case HeaterProgress::Conflict:
        strlcpy(message, "Heater settings changed on the relay. Reload the page and review the current values.", sizeof(message));
        done = true;
        break;
      case HeaterProgress::Rejected:
        snprintf(message, sizeof(message), "%s rejected by the greenhouse relay.", action);
        done = true;
        break;
      case HeaterProgress::Cancelled:
        snprintf(message, sizeof(message), "%s cancelled after the relay configuration changed.", action);
        done = true;
        break;
      case HeaterProgress::Unconfirmed:
        snprintf(message, sizeof(message), "%s: the greenhouse relay did not confirm completion.", action);
        done = true;
        break;
      default:
        snprintf(message, sizeof(message), "%s: the relay reported a failure.", action);
        done = true;
        break;
    }
    if (json.length() > 1) json += ',';
    char row[205];
    snprintf(row, sizeof(row), "{\"id\":%lu,\"done\":%s,\"saved\":%s,\"revision\":%u,\"text\":\"%s\"}",
             static_cast<unsigned long>(job.id), done ? "true" : "false",
             job.progress == HeaterProgress::Saved ? "true" : "false", job.revision, message);
    json += row;
  }
  json += ']';
  web.sendHeader("Cache-Control", "no-store");
  web.send(200, "application/json", json);
}

namespace {

template<typename Output>
void writeHeaterForms(Output& web, const String& csrf, const gh::HeaterConfig& data,
                      uint32_t peerSession, uint16_t peerRevision, bool showInterval) {
  char peerFields[130]{};
  if (peerSession) {
    snprintf(peerFields, sizeof(peerFields),
             "<input type=\"hidden\" name=\"session\" value=\"%lu\"><input type=\"hidden\" name=\"revision\" value=\"%u\">",
             static_cast<unsigned long>(peerSession), peerRevision);
  }
  web.sendContent_P(PSTR(R"HTML(
<form id="heater-send" action="heater/send" method="post"><input type="hidden" name="csrf" value=")HTML"));
  web.sendContent(csrf);
  web.sendContent_P(PSTR("\">"));
  if (peerSession) web.sendContent(peerFields);
  web.sendContent_P(PSTR(R"HTML(</form>
<form id="heater-config" action="heater/config" method="post">
<input type="hidden" name="csrf" value=")HTML"));
  web.sendContent(csrf);
  web.sendContent_P(PSTR("\">"));
  if (peerSession) web.sendContent(peerFields);
  web.sendContent_P(PSTR(R"HTML(
  <section>
    <h2>Heater codes</h2>
    <p class="muted">Paste a captured KaKu code. The row sets the ON or OFF command. Save changed codes before sending.</p>
    <p id="heater-status" role="status"></p>
)HTML"));
  char html[430];
  for (unsigned i = 0; i < HeaterActionCount; ++i) {
    char value[12]{};
    if (data.codes[i].bits) {
      snprintf(value, sizeof(value), data.codes[i].bits == 12 ? "0x%03lX" : "0x%08lX",
               static_cast<unsigned long>(data.codes[i].value));
    }
    snprintf(html, sizeof(html),
             "<label for=\"heater-code%u\">%s</label>"
             "<div style=\"display:flex;gap:8px;align-items:center\">"
             "<input id=\"heater-code%u\" name=\"code%u\" value=\"%s\" placeholder=\"0x3706CA91\" maxlength=\"10\" "
             "spellcheck=\"false\" autocomplete=\"off\"><button type=\"submit\" form=\"heater-send\" name=\"action\" "
             "value=\"%u\" aria-label=\"Send %s\" style=\"margin:0\">Send</button></div>",
             i, HeaterNames[i], i, i, value, i + 1, HeaterNames[i]);
    web.sendContent(html);
  }
  web.sendContent_P(PSTR(R"HTML(
  </section>
  <section>
    <h2>Temperature triggers</h2>
    <p class="muted">Leave a temperature blank to disable its trigger.</p>
)HTML"));
  if (showInterval) {
    snprintf(html, sizeof(html), "<label for=\"heater-interval\">Automatic check interval (minutes)</label>"
             "<input id=\"heater-interval\" name=\"interval\" type=\"number\" min=\"1\" max=\"%u\" value=\"%u\" required>",
             MaxHeaterIntervalMinutes, data.intervalMinutes);
    web.sendContent(html);
  }
  for (unsigned i = 0; i < HeaterTriggerCount; ++i) {
    const auto& trigger = data.triggers[i];
    char temperature[12]{};
    if (validTemperature(trigger.temperature)) snprintf(temperature, sizeof(temperature), "%.2f", trigger.temperature / 100.0);
    snprintf(html, sizeof(html),
             "<fieldset style=\"margin:10px 0\"><legend>Trigger %u</legend>"
             "<label for=\"heater-temp%u\">Temperature (°C)</label>"
             "<input id=\"heater-temp%u\" name=\"temp%u\" type=\"number\" min=\"-55\" max=\"125\" step=\"0.01\" value=\"%s\">"
             "<div style=\"display:flex;flex-wrap:wrap;gap:12px\"><label>Higher to lower",
             i + 1, i, i, i, temperature);
    web.sendContent(html);
    showActions(web, "fall", i, trigger.falling);
    web.sendContent_P(PSTR("</label><label>Lower to higher"));
    showActions(web, "rise", i, trigger.rising);
    web.sendContent_P(PSTR("</label></div></fieldset>"));
  }
  web.sendContent_P(PSTR(R"HTML(
    <button>Save heater settings</button>
    <p id="heater-config-status" role="status"></p>
  </section>
</form>
<script>
const heaterStatusRequests = new WeakMap();
async function watchHeaterJob(id, status, marker) {
  const end = Date.now() + 105000;
  while (Date.now() < end && heaterStatusRequests.get(status) === marker) {
    try {
      const response = await fetch('heater/status', {cache: 'no-store'});
      const jobs = response.ok ? await response.json() : [];
      const job = jobs.find(entry => entry.id === id);
      if (job && heaterStatusRequests.get(status) === marker) {
        status.textContent = job.text;
        if (job.saved) {
          for (const id of ['heater-send', 'heater-config']) {
            const field = document.getElementById(id).elements.namedItem('revision');
            if (field) field.value = job.revision;
          }
        }
        if (job.done) return;
      }
    } catch {}
    await new Promise(resolve => setTimeout(resolve, 1250));
  }
  if (heaterStatusRequests.get(status) === marker) status.textContent = 'Completion could not be confirmed.';
}
for (const form of [document.getElementById('heater-send'), document.getElementById('heater-config')]) {
  form.addEventListener('submit', async event => {
    event.preventDefault();
    const button = event.submitter;
    const data = new URLSearchParams(new FormData(form));
    if (button?.name) data.set(button.name, button.value);
    const status = document.getElementById(form.id === 'heater-send' ? 'heater-status' : 'heater-config-status');
    const marker = {};
    heaterStatusRequests.set(status, marker);
    status.textContent = 'Working…';
    if (button) button.disabled = true;
    try {
      const response = await fetch(form.getAttribute('action'), {method: 'POST', body: data});
      const type = response.headers.get('Content-Type') || '';
      if (response.status === 202 && type.startsWith('application/json')) {
        const job = await response.json();
        await watchHeaterJob(job.id, status, marker);
      } else {
        const message = type.startsWith('text/plain') ? await response.text() : 'Relay request failed.';
        if (heaterStatusRequests.get(status) === marker) status.textContent = message;
      }
    } catch { if (heaterStatusRequests.get(status) === marker) status.textContent = 'Relay unavailable.'; }
    finally { if (button) button.disabled = false; }
  });
}
</script>
)HTML"));
}

}  // namespace

void gh::showHeaterForms(WebServer& web, const String& csrf, const HeaterConfig& data,
                         uint32_t peerSession, uint16_t peerRevision, bool showInterval) {
  writeHeaterForms(web, csrf, data, peerSession, peerRevision, showInterval);
}

void gh::showHeaterForms(HtmlResponse& page, const String& csrf, const HeaterConfig& data) {
  writeHeaterForms(page, csrf, data, 0, 0, true);
}

#endif
