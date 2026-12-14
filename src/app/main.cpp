// Voice assistant firmware (ESP32-S3 N16R8).
// Idle -> VAD trips -> 2 s clip to /api/wake_check -> (chime) -> record prompt ->
// /api/stream_audio -> play returned WAV. LEDs show state; blue = main voice, amber = second voice.
#include <Arduino.h>
#include <WiFi.h>
#include <Wire.h>
#include "app_config.h"
#include "console.h"
#include "led.h"
#include "touch_ctl.h"
#include "leds.h"
#include "audio_in.h"
#include "audio_out.h"
#include "net.h"

static int16_t *rec = nullptr;          // PSRAM prompt buffer
static int16_t chunk[256];

static void fail_flash(const char *why) {
  out.printf("ERR %s\n", why);
  leds_set(LedMode::ERROR);
  uint32_t t = millis();
  while (millis() - t < 1500) { leds_update(); delay(10); }
  leds_set(LedMode::IDLE);
}

static void play_reply(const ServerReply &r) {
  bool alt = reply_is_alt(r);
  if (r.audio_url.length() == 0) { fail_flash("no audio_url in reply"); return; }
  leds_set(alt ? LedMode::SPEAKING_ALT : LedMode::SPEAKING_MAIN);
  if (r.reply_text.length()) out.printf("SAY %s\n", r.reply_text.c_str());
  bool interrupted = r.interrupt_url.length() && r.interrupt_cut_ms > 0;
  bool ok = spk_play_url(r.audio_url, interrupted ? r.interrupt_cut_ms : 0);
  if (ok && interrupted && !spk_stopped_by_touch()) {
    out.printf("CUT Second voice interrupts: %s\n", r.interrupt_text.c_str());
    leds_set(LedMode::SPEAKING_ALT);
    spk_play_url(r.interrupt_url);
  }
  mic_flush();
  if (!ok) { fail_flash("audio playback failed"); return; }
  out.println("DONE");
  leds_set(LedMode::IDLE);
}

static void play_chime_url(const String &url) {
  leds_set(LedMode::SPEAKING_ALT);
  spk_play_url(url);
  mic_flush();
}

// Tap on the ring while idle: skip the wake phrase and listen straight away (main voice).
static void listen_now() {
  ServerReply r;
  out.println("TOUCH tap: listening without the wake phrase");
  mic_flush(100);
  leds_set(LedMode::LISTENING);
  size_t n = mic_record_vad(rec, PROMPT_SAMPLES, TAP_LISTEN_TIMEOUT);
  if (n == 0) { out.printf("no prompt heard (loudest chunk p2p=%d, threshold %d)\n", (int)mic_last_peak(), mic_threshold()); leds_set(LedMode::IDLE); return; }
  leds_set(LedMode::THINKING);
  if (!net_stream_audio(rec, n, "main", r)) { fail_flash("stream_audio failed"); return; }
  play_reply(r);
}

static void conversation(const int16_t *pre, size_t pre_n) {
  ServerReply r;
  out.println("STAGE1 voice detected, wake check");
  leds_set(LedMode::WAKE_CHECK);
  mic_record(rec, WAKE_SAMPLES, pre, pre_n);

  if (!net_wake_check(rec, WAKE_SAMPLES, r)) { fail_flash("wake_check failed"); return; }
  if (!r.wake) { out.println("STAGE1 rejected (no wake phrase)"); leds_set(LedMode::IDLE); return; }
  String wake_voice = r.voice;   // "alt" if you used its wake word, else "main"
  out.printf("STAGE2 wake verified (voice=%s)\n", wake_voice.c_str());

  if (r.chime_url.length()) play_chime_url(r.chime_url);

  leds_set(LedMode::LISTENING);
  size_t n = mic_record_vad(rec, PROMPT_SAMPLES);
  if (n == 0) { out.printf("STAGE2 no prompt heard (loudest chunk p2p=%d, threshold %d)\n", (int)mic_last_peak(), mic_threshold()); leds_set(LedMode::IDLE); return; }
  out.printf("STAGE3 prompt %u samples, sending\n", (unsigned)n);

  leds_set(LedMode::THINKING);
  if (!net_stream_audio(rec, n, wake_voice, r)) { fail_flash("stream_audio failed"); return; }
  play_reply(r);
}

// ---- Serial bench commands (no mic needed) ----
static void handle_cmd(String line) {
  line.trim();
  if (!line.length()) return;
  String cmd = line, arg;
  int sp = line.indexOf(' ');
  if (sp > 0) { cmd = line.substring(0, sp); arg = line.substring(sp + 1); arg.trim(); }
  cmd.toLowerCase();
  ServerReply r;

  if (cmd == "ping" || cmd == "status") {
    bool ok = net_status(r);
    out.printf("%s status wifi=%s rssi=%d server=%s psram_free=%u heap_free=%u\n",
                  ok ? "OK" : "ERR", net_up() ? "up" : "down", WiFi.RSSI(), ok ? "online" : "unreachable",
                  (unsigned)ESP.getFreePsram(), (unsigned)ESP.getFreeHeap());
  } else if (cmd == "ask") {
    if (!arg.length()) { out.println("ERR usage: ask [alt] <text>"); return; }
    String voice = "";
    if (arg.startsWith("alt ")) { voice = "alt"; arg = arg.substring(4); }
    leds_set(LedMode::THINKING);
    if (!net_ask(arg, r, voice)) { fail_flash("ask failed"); return; }
    out.printf("OK ask voice=%s led_state=%s\n", r.voice.c_str(), r.led_state.c_str());
    play_reply(r);
  } else if (cmd == "chime") {
    if (!net_chime(r)) { fail_flash("no chime (is static/chime.wav present?)"); return; }
    out.println("OK chime");
    play_reply(r);
  } else if (cmd == "leds") {
    led_debug(arg);
  } else if (cmd == "touch") {
    touch_debug(arg);
  } else if (cmd == "gain") {
    if (arg.length()) mic_set_gain(arg.toFloat());
    out.printf("OK mic gain %.2f (type 'mic' and talk to see levels)\n", mic_gain());
  } else if (cmd == "vad") {
    if (arg.length()) mic_set_threshold(arg.toInt());
    out.printf("OK voice trigger p2p > %d\n", mic_threshold());
  } else if (cmd == "vol") {
    if (arg.length()) spk_set_volume(arg.toFloat() / 100.0f);
    out.printf("OK volume %.0f%%\n", spk_volume() * 100);
  } else if (cmd == "led") {
    out.println(leds_set_by_name(arg) ? "OK led" : "ERR led names: boot idle wake listening thinking main alt error");
  } else if (cmd == "mic") {
    out.printf("OK mic: peak-to-peak for 3 s (talk/clap), gain %.1f, trigger %d\n", mic_gain(), mic_threshold());
    uint32_t t = millis();
    while (millis() - t < 3000) {
      size_t n = mic_read(chunk, 256, 50);
      out.printf("p2p=%d\n", (int)peak_to_peak(chunk, n));
      leds_update();
      delay(100);
    }
  } else if (cmd == "help") {
    out.println("OK cmds: status | ask <text> | chime | led <name> | leds <debug> | touch [log on|off] | vol [0-100] | mic | gain [x] | vad [n] | help");
  } else {
    out.printf("ERR unknown '%s' (try help)\n", cmd.c_str());
  }
}

void setup() {
  rgbLedWrite(48, 0, 0, 0);   // devkit onboard RGB off (GPIO48 on v1.0, GPIO38 on v1.1)
  rgbLedWrite(38, 0, 0, 0);
  console_begin();
  out.println("\nBOOT open-home-speaker");
  out.printf("pins spk bclk=%d lrc=%d din=%d | pdm clk=%d din=%d | i2c sda=%d scl=%d | intreq=%d\n",
             PIN_SPK_BCLK, PIN_SPK_LRC, PIN_SPK_DIN, PIN_PDM_CLK, PIN_PDM_DIN, PIN_I2C_SDA, PIN_I2C_SCL, PIN_INTREQ);

  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL, I2C_HZ);
  out.println(led_begin(Wire) ? "OK led ring" : "ERR led drivers not answering (check 5V/3V3 on the daughterboard)");
  leds_set(LedMode::BOOT);
  leds_update();                       // yellow right away; stays until the server answers
  out.println(touch_begin(Wire) ? "OK touch controller awake" : "WARN touch controller not answering (touch and light disabled)");

  rec = (int16_t *)ps_malloc(PROMPT_SAMPLES * sizeof(int16_t));
  if (!rec) rec = (int16_t *)malloc(PROMPT_SAMPLES * sizeof(int16_t));
  if (!rec) { out.println("ERR cannot allocate record buffer"); leds_set(LedMode::ERROR); while (true) { leds_update(); delay(20); } }
  out.printf("OK record buffer %u bytes\n", (unsigned)(PROMPT_SAMPLES * sizeof(int16_t)));

  out.println(spk_init() ? "OK speaker i2s (port 1)" : "ERR speaker i2s init");
  out.println(mic_init() ? "OK pdm mics (port 0)" : "ERR pdm mic init");

  out.print("Wi-Fi");
  if (!net_connect(WIFI_TIMEOUT_MS)) out.println("\nERR wifi timeout (will keep retrying)");
  ServerReply r;
  bool online = net_status(r);
  if (online) out.printf("OK server online (chime file: see /api/status)\n");
  else out.println("WARN server unreachable, check SERVER_HOST in secrets.h");

  leds_set(online ? LedMode::READY : LedMode::ERROR);   // green = connected, red blink = no server; then off
  for (uint32_t t = millis(); millis() - t < 1500; delay(10)) leds_update();

  leds_set(LedMode::IDLE);
  out.println("OK ready - say the wake word, tap the ring, rotate it for volume, or type help");
}

void loop() {
  leds_update();
  console_poll([](const String &l) { handle_cmd(l); });
  touch_poll();
  net_keepalive();

  if (ENABLE_TELEMETRY) {
    static uint32_t last_tel = 0;
    if (millis() - last_tel > TELEMETRY_MS) { last_tel = millis(); net_telemetry(); }
  }

  static uint32_t last_hb = 0;
  if (millis() - last_hb > 10000) {
    last_hb = millis();
    out.printf("HB alive uptime=%lus wifi=%s\n", (unsigned long)(millis() / 1000), net_up() ? "up" : "down");
  }

  if (leds_mode() != LedMode::IDLE) { touch_take_tap(); return; }   // only listen while idle (drop stray taps)
  if (touch_take_tap()) { listen_now(); return; }
  size_t n = mic_read(chunk, 256, 10);
  if (n && net_up() && peak_to_peak(chunk, n) > mic_threshold()) conversation(chunk, n);
}
