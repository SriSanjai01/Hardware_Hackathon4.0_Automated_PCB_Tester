// Wi-Fi credentials set from the dashboard over USB and kept in flash.
// Nothing is typed into the code: WIFI_SSID and WIFI_PASS are filled in at start-up.
//
//   setup():    wifiSetupBegin();
//   loop():     wifiSetupLoop();
//   messages:   wifiSetupHandle(doc);   // wifi_set, wifi_get, wifi_clear
//
// The password is never sent back over USB.
#pragma once
#include <ArduinoJson.h>
#include <Preferences.h>
#include <WiFi.h>

char WIFI_SSID[33] = "";
char WIFI_PASS[65] = "";

static const uint32_t WIFI_TIMEOUT_MS = 20000;
static Preferences wifiPrefs;
static const char *wifiState = "off";   // off, connecting, connected, failed
static uint32_t wifiStartedMs = 0;
static volatile uint8_t wifiLastReason = 0;

static const char *wifiReasonText() {
  switch (wifiLastReason) {
    case WIFI_REASON_NO_AP_FOUND: return "network not found (the ESP32-C6 needs 2.4 GHz)";
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD: return "network found, but its security type does not match (WPA2 or WPA3 needed)";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT: return "could not sign in: check the password";
    default: return "no connection";
  }
}

static void wifiSendStatus() {
  JsonDocument d;
  d["msg_type"] = "wifi_status";
  d["state"] = wifiState;
  d["ssid"] = WIFI_SSID;
  if (!strcmp(wifiState, "connected")) {
    d["ip"] = WiFi.localIP().toString();
    d["rssi"] = WiFi.RSSI();
  }
  if (!strcmp(wifiState, "failed")) {
    d["reason"] = wifiReasonText();
    d["code"] = wifiLastReason;
  }
  serializeJson(d, Serial);
  Serial.println();
}

static void wifiSendError(const char *cmd, const char *error) {
  JsonDocument d;
  d["msg_type"] = "error";
  d["cmd"] = cmd;
  d["error"] = error;
  serializeJson(d, Serial);
  Serial.println();
}

static void wifiConnect() {
  wifiLastReason = 0;
  wifiStartedMs = millis();
  wifiState = "connecting";
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, strlen(WIFI_PASS) ? WIFI_PASS : nullptr);
}

void wifiSetupBegin() {
  WiFi.persistent(false);  // this file stores the credentials itself
  WiFi.onEvent([](arduino_event_id_t, arduino_event_info_t info) {
    // the library disconnects by itself between retries: that is not the failure reason
    uint8_t reason = info.wifi_sta_disconnected.reason;
    if (reason != WIFI_REASON_ASSOC_LEAVE && reason != WIFI_REASON_STA_LEAVING) wifiLastReason = reason;
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  wifiPrefs.begin("fptwifi", false);
  if (wifiPrefs.isKey("ssid")) strlcpy(WIFI_SSID, wifiPrefs.getString("ssid").c_str(), sizeof(WIFI_SSID));
  if (wifiPrefs.isKey("pass")) strlcpy(WIFI_PASS, wifiPrefs.getString("pass").c_str(), sizeof(WIFI_PASS));
  if (strlen(WIFI_SSID)) wifiConnect();
}

// Reports each change of state. A dropped link is retried by the Wi-Fi driver.
void wifiSetupLoop() {
  if (!strcmp(wifiState, "off")) return;
  const char *was = wifiState;
  if (WiFi.status() == WL_CONNECTED) wifiState = "connected";
  else if (!strcmp(wifiState, "connected")) { wifiState = "connecting"; wifiStartedMs = millis(); }
  else if (!strcmp(wifiState, "connecting") && millis() - wifiStartedMs > WIFI_TIMEOUT_MS) wifiState = "failed";
  if (strcmp(was, wifiState)) wifiSendStatus();
}

void wifiSetupHandle(JsonDocument &m) {
  String t = m["msg_type"] | "";
  if (t == "wifi_get") { wifiSendStatus(); return; }
  if (t == "wifi_clear") {
    wifiPrefs.clear();
    WIFI_SSID[0] = WIFI_PASS[0] = '\0';
    WiFi.disconnect(true);
    wifiState = "off";
    wifiSendStatus();
    return;
  }
  if (t != "wifi_set") { wifiSendError(t.c_str(), "unknown msg_type"); return; }

  const char *ssid = m["ssid"] | "";
  const char *pass = m["pass"] | "";
  size_t sl = strlen(ssid), pl = strlen(pass);
  if (sl < 1 || sl > 32) { wifiSendError("wifi_set", "Wi-Fi name must be 1-32 characters"); return; }
  if (pl && (pl < 8 || pl > 64)) { wifiSendError("wifi_set", "password must be 8-64 characters, or empty for an open network"); return; }
  bool saved = wifiPrefs.putString("ssid", ssid) == sl;
  if (pl) saved = wifiPrefs.putString("pass", pass) == pl && saved;
  else if (wifiPrefs.isKey("pass")) saved = wifiPrefs.remove("pass") && saved;
  if (!saved) { wifiSendError("wifi_set", "could not save to flash"); return; }
  strlcpy(WIFI_SSID, ssid, sizeof(WIFI_SSID));
  strlcpy(WIFI_PASS, pass, sizeof(WIFI_PASS));
  wifiConnect();
  wifiSendStatus();
}
