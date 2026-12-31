#pragma once

#include <Arduino.h>
#include <WebServer.h>

namespace gh {

const char PageStart[] PROGMEM = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>)HTML";
const char PageStyleAndBody[] PROGMEM = R"HTML(</title>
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
  progress { display: block; width: min(100%, 400px); accent-color: #1d5a41; }
  form button { margin-top: 12px; }
  [hidden], input[hidden] { display: none; }
</style></head><body>
)HTML";

static inline void appendPageHead(String& page, const __FlashStringHelper* title) {
  page += FPSTR(PageStart);
  page += title;
  page += FPSTR(PageStyleAndBody);
}

// Buffer pages on the C6L and house T190 so their tunnels can forward a
// fixed-length response without a series of small HTTP chunks.
class HtmlResponse {
 public:
  HtmlResponse(WebServer& web, size_t capacity) : web_(web) {
    web_.sendHeader("Cache-Control", "no-store");
#if defined(GREENHOUSE_UNIT_C6L) || (defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY))
    ready_ = body_.reserve(capacity);
#else
    (void)capacity;
    web_.setContentLength(CONTENT_LENGTH_UNKNOWN);
    web_.send(200, ContentType, "");
#endif
  }

  void sendContent(const String& content) { sendContent(content.c_str(), content.length()); }

  void sendContent(const char* content, size_t length) {
#if defined(GREENHOUSE_UNIT_C6L) || (defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY))
    if (ready_ && length) ready_ = body_.concat(content, length);
#else
    web_.sendContent(content, length);
#endif
  }

  void sendContent_P(PGM_P content) {
#if defined(GREENHOUSE_UNIT_C6L) || (defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY))
    sendContent(content, strlen_P(content));
#else
    web_.sendContent_P(content);
#endif
  }

  void finish() {
#if defined(GREENHOUSE_UNIT_C6L) || (defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY))
    if (ready_) web_.send(200, ContentType, body_);
    else web_.send(503, "text/plain", "Not enough memory to render the page. Please retry.");
#else
    web_.sendContent("");
#endif
  }

 private:
  static constexpr const char* ContentType = "text/html; charset=utf-8";
  WebServer& web_;
#if defined(GREENHOUSE_UNIT_C6L) || (defined(GREENHOUSE_T190) && defined(GREENHOUSE_LORA_GATEWAY))
  String body_;
  bool ready_;
#endif
};

}  // namespace gh
