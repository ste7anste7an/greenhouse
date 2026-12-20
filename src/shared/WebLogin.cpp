#include "WebLogin.h"

bool gh::authorizeWeb(WebServer& web, const char* realm, const char* password, const String* csrf) {
  web.sendHeader("Cache-Control", "no-store");
  if (!*password) {
    web.send(503, "text/plain", "Login password unavailable.");
    return false;
  }
  if (!web.authenticate("admin", password)) {
    web.requestAuthentication(DIGEST_AUTH, realm);
    return false;
  }
  if (csrf && web.arg("csrf") != *csrf) {
    web.send(403, "text/plain", "Open Settings again and retry.");
    return false;
  }
  return true;
}

bool gh::validWebPassword(const String& password) {
  if (password == DefaultSetupLogin) {
    return true;
  }
  if (password.length() < 8 || password.length() > 64) {
    return false;
  }
  for (size_t index = 0; index < password.length(); ++index) {
    if (password[index] < ' ' || password[index] > '~') {
      return false;
    }
  }
  return true;
}

String gh::passwordForm(const char* action, const String& csrf) {
  String form = F("<form method=\"post\" action=\"");
  form += action;
  form += F("\"><input type=\"hidden\" name=\"csrf\" value=\"");
  form += csrf;
  form += F("\"><label for=\"newPassword\">New login password</label>"
            "<input id=\"newPassword\" name=\"newPassword\" type=\"password\" minlength=\"5\" maxlength=\"64\" "
            "required autocomplete=\"new-password\" pattern=\"admin|[ -~]{8,64}\">"
            "<button>Change login password</button></form>");
  return form;
}

void gh::sendPasswordSaved(WebServer& web, const char* settingsPath) {
  String page = F("<!doctype html><meta charset=\"utf-8\"><meta name=\"viewport\" "
                  "content=\"width=device-width, initial-scale=1\"><title>Password changed</title>"
                  "<p>Password saved. Sign in again with your new password.</p><a href=\"");
  page += settingsPath;
  page += F("\">Return to settings</a>");
  web.send(200, "text/html; charset=utf-8", page);
}
