// Speaker bring-up: ESP32-S3 (N16R8) -> I2S -> MAX98357A -> 4-ohm speaker.
// Serial commands: ping | tone | sweep | chime | stop | help
#include <Arduino.h>
#include <math.h>
#include "driver/i2s_std.h"
#include "config.h"

// ---------- I2S ----------
static i2s_chan_handle_t tx_chan = nullptr;

static bool i2s_init() {
  i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  chan_cfg.auto_clear = true;  // send silence when no data is queued
  if (i2s_new_channel(&chan_cfg, &tx_chan, nullptr) != ESP_OK) return false;

  i2s_std_config_t cfg = {
    .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {
      .mclk = I2S_GPIO_UNUSED,
      .bclk = (gpio_num_t)PIN_I2S_BCLK,
      .ws   = (gpio_num_t)PIN_I2S_LRC,
      .dout = (gpio_num_t)PIN_I2S_DIN,
      .din  = I2S_GPIO_UNUSED,
      .invert_flags = {false, false, false},
    },
  };
  if (i2s_channel_init_std_mode(tx_chan, &cfg) != ESP_OK) return false;
  return i2s_channel_enable(tx_chan) == ESP_OK;
}

// ---------- Playback state ----------
// A playback is a list of segments; each segment is a sine (optionally swept
// exponentially from f0 to f1) with its own duration and amplitude.
struct Segment { float f0, f1; uint32_t frames; float amp; };

static const int MAX_SEGS = 8;
static Segment segs[MAX_SEGS];
static int seg_count = 0, seg_idx = 0;
static uint32_t seg_pos = 0;     // frames played within current segment
static double phase = 0.0;
static bool playing = false;
static const char *active_name = "idle";

static uint32_t ms_to_frames(uint32_t ms) { return (uint64_t)ms * AUDIO_SAMPLE_RATE / 1000; }

static void start_playback(const char *name) {
  seg_idx = 0; seg_pos = 0; phase = 0.0; playing = seg_count > 0; active_name = name;
}

static void stop_playback() {
  playing = false; active_name = "idle";
  if (tx_chan) i2s_channel_disable(tx_chan), i2s_channel_enable(tx_chan);  // flush DMA -> silence
}

// Generate + write one chunk. Returns false when playback finished.
static void play_step() {
  static int16_t buf[AUDIO_CHUNK_FRAMES * 2];
  int n = 0;
  while (n < AUDIO_CHUNK_FRAMES && seg_idx < seg_count) {
    const Segment &s = segs[seg_idx];
    float t = (float)seg_pos / (float)s.frames;                       // 0..1 in segment
    float f = (s.f0 == s.f1) ? s.f0 : s.f0 * powf(s.f1 / s.f0, t);    // exponential sweep
    phase += 2.0 * M_PI * f / AUDIO_SAMPLE_RATE;
    if (phase > 2.0 * M_PI) phase -= 2.0 * M_PI;

    // linear fade in/out
    uint32_t fade = ms_to_frames(FADE_MS);
    if (fade * 2 > s.frames) fade = s.frames / 2;
    float env = 1.0f;
    if (seg_pos < fade) env = (float)seg_pos / fade;
    else if (seg_pos + fade > s.frames) env = (float)(s.frames - seg_pos) / fade;

    int16_t v = (int16_t)(sinf((float)phase) * s.amp * env * 32767.0f);
    buf[n * 2] = v; buf[n * 2 + 1] = v;   // L = R
    n++;
    if (++seg_pos >= s.frames) { seg_idx++; seg_pos = 0; }
  }
  size_t written = 0;
  if (n > 0 && i2s_channel_write(tx_chan, buf, n * 4, &written, 1000) != ESP_OK) {
    Serial.println("ERR i2s write failed");
    playing = false; active_name = "idle"; return;
  }
  if (seg_idx >= seg_count) {
    playing = false; active_name = "idle";
    Serial.println("DONE");
  }
}

// ---------- Commands ----------
static float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

static bool check_args(float f0, float f1, long ms, float amp) {
  if (f0 < MIN_FREQ_HZ || f0 > MAX_FREQ_HZ || f1 < MIN_FREQ_HZ || f1 > MAX_FREQ_HZ) {
    Serial.printf("ERR freq must be %.0f..%.0f Hz\n", MIN_FREQ_HZ, MAX_FREQ_HZ); return false;
  }
  if (ms <= 0 || ms > MAX_DURATION_MS) { Serial.printf("ERR duration must be 1..%d ms\n", MAX_DURATION_MS); return false; }
  if (amp < 0.0f || amp > 1.0f) { Serial.println("ERR amp must be 0..1"); return false; }
  return true;
}

static void report(const char *name, float f0, float f1, long ms, float amp) {
  if (f0 == f1) Serial.printf("OK %s freq=%.1fHz dur=%ldms amp=%.3f sr=%d\n", name, f0, ms, amp, AUDIO_SAMPLE_RATE);
  else          Serial.printf("OK %s %.1f->%.1fHz dur=%ldms amp=%.3f sr=%d\n", name, f0, f1, ms, amp, AUDIO_SAMPLE_RATE);
}

static void cmd_tone(float f, long ms, float amp) {
  if (!check_args(f, f, ms, amp)) return;
  float a = clampf(amp, 0, MAX_AMPLITUDE);
  if (a != amp) Serial.printf("WARN amp capped to %.2f\n", a);
  stop_playback();
  segs[0] = {f, f, ms_to_frames(ms), a}; seg_count = 1;
  start_playback("tone"); report("tone", f, f, ms, a);
}

static void cmd_sweep(float f0, float f1, long ms, float amp) {
  if (!check_args(f0, f1, ms, amp)) return;
  float a = clampf(amp, 0, MAX_AMPLITUDE);
  if (a != amp) Serial.printf("WARN amp capped to %.2f\n", a);
  stop_playback();
  segs[0] = {f0, f1, ms_to_frames(ms), a}; seg_count = 1;
  start_playback("sweep"); report("sweep", f0, f1, ms, a);
}

static void cmd_chime() {
  stop_playback();
  const float notes[] = {523.25f, 659.25f, 783.99f, 1046.50f};  // C5 E5 G5 C6
  seg_count = 0;
  for (float n : notes) segs[seg_count++] = {n, n, ms_to_frames(220), DEFAULT_AMPLITUDE};
  segs[seg_count - 1].frames = ms_to_frames(500);
  start_playback("chime");
  Serial.printf("OK chime amp=%.3f sr=%d\n", DEFAULT_AMPLITUDE, AUDIO_SAMPLE_RATE);
}

static void handle_line(String line) {
  line.trim();
  if (line.length() == 0) return;
  char cmd[16] = {0};
  float a = 0, b = 0, c = 0, d = 0;
  // sscanf on a copy; commands have <=4 args
  const char *s = line.c_str();
  sscanf(s, "%15s", cmd);
  String c_ = cmd; c_.toLowerCase();

  if (c_ == "ping") {
    Serial.printf("OK pong state=%s sr=%d bits=%d amp_default=%.2f amp_max=%.2f\n",
                  active_name, AUDIO_SAMPLE_RATE, AUDIO_BITS, DEFAULT_AMPLITUDE, MAX_AMPLITUDE);
  } else if (c_ == "tone") {
    int n = sscanf(s, "%*s %f %f %f", &a, &b, &c);
    if (n < 2) { Serial.println("ERR usage: tone <freq_hz> <duration_ms> <amp_0_to_1>"); return; }
    cmd_tone(a, (long)b, n >= 3 ? c : DEFAULT_AMPLITUDE);
  } else if (c_ == "sweep") {
    int n = sscanf(s, "%*s %f %f %f %f", &a, &b, &c, &d);
    if (n < 3) { Serial.println("ERR usage: sweep <start_hz> <end_hz> <duration_ms> <amp_0_to_1>"); return; }
    cmd_sweep(a, b, (long)c, n >= 4 ? d : DEFAULT_AMPLITUDE);
  } else if (c_ == "chime") {
    cmd_chime();
  } else if (c_ == "stop") {
    stop_playback(); Serial.println("OK stopped");
  } else if (c_ == "help") {
    Serial.println("OK cmds: ping | tone <hz> <ms> <amp> | sweep <hz0> <hz1> <ms> <amp> | chime | stop");
  } else {
    Serial.printf("ERR unknown command '%s'\n", cmd);
  }
}

static void poll_serial() {
  static String line;
  while (Serial.available()) {
    char ch = (char)Serial.read();
    if (ch == '\n' || ch == '\r') { handle_line(line); line = ""; }
    else if (line.length() < 80) line += ch;
  }
}

void setup() {
  Serial.begin(SERIAL_BAUD);
  delay(500);
  if (PIN_AMP_SD >= 0) { pinMode(PIN_AMP_SD, OUTPUT); digitalWrite(PIN_AMP_SD, HIGH); }
  Serial.println();
  Serial.printf("BOOT speaker-bringup BCLK=%d LRC=%d DIN=%d SD=%d\n", PIN_I2S_BCLK, PIN_I2S_LRC, PIN_I2S_DIN, PIN_AMP_SD);
  if (i2s_init()) Serial.printf("OK i2s ready sr=%d bits=%d\n", AUDIO_SAMPLE_RATE, AUDIO_BITS);
  else Serial.println("ERR i2s init failed");
}

void loop() {
  poll_serial();
  if (playing) { play_step(); return; }   // blocks only for one ~16 ms DMA chunk
  delay(2);
#if AUTO_PLAY_MS > 0
  static uint32_t last_auto = 0;
  static bool first = true;
  if (first || millis() - last_auto >= AUTO_PLAY_MS) {
    first = false;
    cmd_chime();                 // prints "OK chime ..."
    last_auto = millis();
    return;
  }
#endif
#if HEARTBEAT_MS > 0
  static uint32_t last_hb = 0;
  if (millis() - last_hb >= HEARTBEAT_MS) {
    last_hb = millis();
    Serial.printf("HB alive uptime=%lus state=%s\n", (unsigned long)(millis() / 1000), active_name);
  }
#endif
}
