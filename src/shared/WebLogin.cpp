#include "WebLogin.h"

namespace {

#if defined(GREENHOUSE_FIRMWARE_PULL) && (defined(GREENHOUSE_LORA_GATEWAY) || defined(GREENHOUSE_RELAY_MAINTENANCE))
gh::GatewayWebServer* gatewayWebServer = nullptr;
#endif

bool authenticateRequest(WebServer& web, const char* realm, const char* password, bool challenge) {
#if defined(GREENHOUSE_FIRMWARE_PULL) && (defined(GREENHOUSE_LORA_GATEWAY) || defined(GREENHOUSE_RELAY_MAINTENANCE))
  if (&web == gatewayWebServer) return gatewayWebServer->authenticateInRealm(realm, password, challenge);
#endif
  if (web.authenticate("admin", password)) return true;
  if (challenge) web.requestAuthentication(DIGEST_AUTH, realm);
  return false;
}

}  // namespace

#if defined(GREENHOUSE_FIRMWARE_PULL) && (defined(GREENHOUSE_LORA_GATEWAY) || defined(GREENHOUSE_RELAY_MAINTENANCE))
gh::GatewayWebServer::GatewayWebServer(int port) : WebServer(port) { gatewayWebServer = this; }

bool gh::GatewayWebServer::authenticateInRealm(const char* realm, const char* password, bool challenge) {
  constexpr uint32_t ChallengeLifetimeMs = 10 * 60 * 1000UL;
  auto& saved = strcmp(realm, "Greenhouse firmware update") == 0 ? firmware_ : dashboard_;
  const uint32_t now = millis();
  const bool expired = !saved.nonce.isEmpty() && now - saved.startedAt >= ChallengeLifetimeMs;
  // WebServer stores one challenge on the server. Select the realm's challenge
  // for this request so an unrelated tab cannot invalidate an active login.
  _srealm = realm;
  _snonce = saved.nonce;
  _sopaque = saved.opaque;
  String authorization = header("Authorization");
  bool supported = authorization.startsWith("Basic ");
  if (authorization.startsWith("Digest ")) {
    String requestPath = _extractParam(authorization, F("uri=\""), '"');
    const int query = requestPath.indexOf('?');
    if (query >= 0) requestPath.remove(query);
    supported = requestPath == uri();
  }
  const bool verified = supported && WebServer::authenticate("admin", password);
  if (verified && !expired) return true;
  if (!challenge) return false;
  if (saved.nonce.isEmpty() || expired) {
    saved.nonce = _getRandomHexString();
    saved.opaque = _getRandomHexString();
    saved.startedAt = now;
  }
  String header = F("Digest realm=\"");
  header += realm;
  header += F("\", qop=\"auth\", nonce=\"");
  header += saved.nonce;
  header += F("\", opaque=\"");
  header += saved.opaque;
  header += '"';
  if (verified && expired) header += F(", stale=true");
  sendHeader("WWW-Authenticate", header);
  send(401, "text/plain", "Authentication required.");
  return false;
}
#endif

bool gh::authenticateWebRequest(WebServer& web, const char* realm, const char* password) {
  return *password && authenticateRequest(web, realm, password, false);
}

bool gh::authorizeWeb(WebServer& web, const char* realm, const char* password, const String* csrf) {
  web.sendHeader("Cache-Control", "no-store");
  if (!*password) {
    web.send(503, "text/plain", "Login password unavailable.");
    return false;
  }
  if (!authenticateRequest(web, realm, password, true)) return false;
  if (csrf && (csrf->isEmpty() || web.arg("csrf") != *csrf)) {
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
