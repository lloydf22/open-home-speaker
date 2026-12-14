#include "net.h"
#include "console.h"
#include "app_config.h"
#include "leds.h"
#include "touch_ctl.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>

bool net_up() { return WiFi.status() == WL_CONNECTED; }

bool net_connect(uint32_t timeout_ms) {
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);   // lower latency, avoids dropped long uploads
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  uint32_t t = millis(), dot = 0;
  while (!net_up()) {
    if (millis() - t > timeout_ms) return false;
    leds_update();
    if (millis() - dot > 500) { out.print("."); dot = millis(); }
    delay(10);
  }
  out.printf("\nOK wifi ip=%s rssi=%d\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
  return true;
}

void net_keepalive() {
  static uint32_t last = 0;
  if (net_up() || millis() - last < 5000) return;
  last = millis();
  out.println("WARN wifi lost, reconnecting");
  WiFi.disconnect();
  WiFi.begin(WIFI_SSID, WIFI_PASS);
}

static void parse_reply(const String &body, ServerReply &r) {
  JsonDocument doc;
  if (deserializeJson(doc, body)) return;
  r.wake       = doc["wake"] | false;
  r.led_state  = String((const char *)(doc["led_state"] | ""));
  r.audio_url  = String((const char *)(doc["audio_url"] | ""));
  r.chime_url  = String((const char *)(doc["chime_url"] | ""));
  r.reply_text = String((const char *)(doc["reply_text"] | ""));
  r.voice      = String((const char *)(doc["voice"] | ""));
  if (doc["interrupt"].is<JsonObject>()) {
    r.interrupt_url    = String((const char *)(doc["interrupt"]["audio_url"] | ""));
    r.interrupt_text   = String((const char *)(doc["interrupt"]["text"] | ""));
    r.interrupt_cut_ms = doc["interrupt"]["cut_ms"] | 0;
  }
}

// The HTTP call below blocks for seconds, so while "thinking" a small task keeps the ring animating.
// Only that task touches the LEDs/I2C meanwhile: the main loop is stuck in the request until we stop it.
static volatile bool anim_run = false, anim_done = true;
static void anim_task(void *) {
  while (anim_run) { leds_update(); vTaskDelay(pdMS_TO_TICKS(20)); }
  anim_done = true;
  vTaskDelete(nullptr);
}
static void anim_start() {
  if (leds_mode() != LedMode::THINKING) return;
  anim_run = true;
  anim_done = false;
  if (xTaskCreate(anim_task, "ledanim", 4096, nullptr, 1, nullptr) != pdPASS) { anim_run = false; anim_done = true; }
}
static void anim_stop() {                       // returns only once the task has finished its last frame
  anim_run = false;
  while (!anim_done) delay(2);
}

static bool request(bool post, const char *url, const void *body, size_t len,
                    const char *ctype, uint32_t timeout_ms, ServerReply &r) {
  r = ServerReply();
  if (!net_up()) { r.http = -1; return false; }
  HTTPClient http;
  http.setConnectTimeout(5000);
  http.setTimeout(timeout_ms);
  if (!http.begin(url)) { r.http = -2; return false; }
  if (ctype) http.addHeader("Content-Type", ctype);
  anim_start();
  r.http = post ? http.POST((uint8_t *)body, len) : http.GET();
  if (r.http > 0) parse_reply(http.getString(), r);
  anim_stop();
  http.end();
  if (!r.ok()) out.printf("ERR %s -> http %d\n", url, r.http);
  return r.ok();
}

bool net_status(ServerReply &r) { return request(false, URL_STATUS, nullptr, 0, nullptr, 5000, r); }

bool net_wake_check(const int16_t *pcm, size_t n, ServerReply &r) {
  return request(true, URL_WAKE_CHECK, pcm, n * 2, "application/octet-stream", 15000, r);
}

bool net_stream_audio(const int16_t *pcm, size_t n, const String &voice, ServerReply &r) {
  String url = URL_STREAM_AUDIO;
  if (voice.length()) url += "?voice=" + voice;   // "main" or "alt", from the wake phrase
  return request(true, url.c_str(), pcm, n * 2, "application/octet-stream", 45000, r);
}

bool net_ask(const String &prompt, ServerReply &r, const String &voice) {
  JsonDocument d;
  d["prompt"] = prompt;
  if (voice.length()) d["voice"] = voice;
  String body;
  serializeJson(d, body);
  return request(true, URL_ASK, body.c_str(), body.length(), "application/json", 45000, r);
}

bool net_chime(ServerReply &r) { return request(false, URL_CHIME, nullptr, 0, nullptr, 5000, r); }

bool net_telemetry() {
  JsonDocument d;
  d["muted"] = false;                       // no mute switch fitted
  if (touch_light() >= 0) d["als"] = touch_light();
  String body;
  serializeJson(d, body);
  ServerReply r;
  return request(true, URL_TELEMETRY, body.c_str(), body.length(), "application/json", 5000, r);
}

// Server today can reply in a second voice or send a chime. Treat the reply as
// the second voice if it says so by led_state, an explicit voice field, or the URL name.
bool reply_is_alt(const ServerReply &r) {
  String u = r.audio_url; u.toLowerCase();
  String v = r.voice;     v.toLowerCase();
  return r.led_state == "alt_chime" || v == "alt" || u.indexOf("/alt_") >= 0;
}
