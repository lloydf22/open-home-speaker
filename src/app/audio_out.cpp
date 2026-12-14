#include "audio_out.h"
#include "app_config.h"
#include "leds.h"
#include "console.h"
#include "touch_ctl.h"
#include <WiFi.h>
#include <HTTPClient.h>
#include "driver/i2s_std.h"

// ESP-IDF v5 i2s_std driver (Arduino core 3.x). The channel stays enabled the
// whole time with auto_clear=true, so the amp sees clean silence (no clock
// start/stop pops) between clips.
static i2s_chan_handle_t tx = nullptr;
static uint32_t cur_rate = 0;
static volatile int32_t level = 0;
static float volume = DEFAULT_VOLUME;              // 0..1, set by rotating the touch ring
static uint32_t volume_changed_ms = 0;
void spk_set_volume(float v) { volume = constrain(v, 0.0f, 1.0f); volume_changed_ms = millis(); }
float spk_volume() { return volume; }
uint32_t spk_volume_changed_ms() { return volume_changed_ms; }
static bool stopped_by_touch = false;
bool spk_stopped_by_touch() { return stopped_by_touch; }
static inline float cur_gain() { return PLAYBACK_MAX_GAIN * volume; }

int32_t spk_level() { return level; }

static bool set_rate(uint32_t rate) {
  if (rate == cur_rate) return true;
  i2s_std_clk_config_t clk = I2S_STD_CLK_DEFAULT_CONFIG(rate);
  i2s_channel_disable(tx);
  esp_err_t e = i2s_channel_reconfig_std_clock(tx, &clk);
  i2s_channel_enable(tx);
  if (e != ESP_OK) { out.printf("ERR i2s clock reconfig %d\n", (int)e); return false; }
  cur_rate = rate;
  return true;
}

bool spk_init() {
  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
  cc.auto_clear = true;
  if (i2s_new_channel(&cc, &tx, nullptr) != ESP_OK) return false;
  i2s_std_config_t cfg = {
    .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(SPK_DEFAULT_RATE),
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {
      .mclk = I2S_GPIO_UNUSED,
      .bclk = (gpio_num_t)PIN_SPK_BCLK,
      .ws   = (gpio_num_t)PIN_SPK_LRC,
      .dout = (gpio_num_t)PIN_SPK_DIN,
      .din  = I2S_GPIO_UNUSED,
      .invert_flags = {false, false, false},
    },
  };
  if (i2s_channel_init_std_mode(tx, &cfg) != ESP_OK) return false;
  cur_rate = SPK_DEFAULT_RATE;
  return i2s_channel_enable(tx) == ESP_OK;
}

static bool read_exact(WiFiClient *s, uint8_t *dst, size_t n, uint32_t timeout_ms) {
  size_t got = 0;
  uint32_t t = millis();
  while (got < n) {
    int a = s->available();
    if (a > 0) {
      got += s->readBytes(dst + got, min((size_t)a, n - got));
      t = millis();
    } else {
      if (!s->connected() || millis() - t > timeout_ms) return false;
      delay(1);
    }
  }
  return true;
}

static bool skip_bytes(WiFiClient *s, uint32_t n) {
  uint8_t tmp[64];
  while (n > 0) {
    size_t c = min((uint32_t)sizeof(tmp), n);
    if (!read_exact(s, tmp, c, 3000)) return false;
    n -= c;
  }
  return true;
}

static uint32_t le32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t le16(const uint8_t *p) { return p[0] | (p[1] << 8); }

bool spk_play_url(const String &url, uint32_t max_ms) {
  if (WiFi.status() != WL_CONNECTED || url.length() == 0) return false;
  stopped_by_touch = false;
  HTTPClient http;
  http.setConnectTimeout(5000);
  http.setTimeout(15000);
  if (!http.begin(url)) return false;
  int code = http.GET();
  if (code != 200) { out.printf("ERR audio GET %d\n", code); http.end(); return false; }
  WiFiClient *s = http.getStreamPtr();

  // --- parse RIFF/WAVE chunks (don't assume a 44-byte header) ---
  uint8_t hdr[12];
  if (!read_exact(s, hdr, 12, 3000) || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) {
    out.println("ERR not a WAV"); http.end(); return false;
  }
  uint16_t channels = 0, bits = 0, fmt_tag = 0;
  uint32_t rate = 0, data_len = 0;
  bool have_fmt = false;
  for (;;) {
    uint8_t ch[8];
    if (!read_exact(s, ch, 8, 3000)) { out.println("ERR WAV truncated"); http.end(); return false; }
    uint32_t sz = le32(ch + 4);
    if (!memcmp(ch, "fmt ", 4)) {
      uint8_t f[16];
      if (sz < 16 || !read_exact(s, f, 16, 3000)) { http.end(); return false; }
      fmt_tag = le16(f); channels = le16(f + 2); rate = le32(f + 4); bits = le16(f + 14);
      have_fmt = true;
      if (!skip_bytes(s, (sz - 16) + (sz & 1))) { http.end(); return false; }
    } else if (!memcmp(ch, "data", 4)) {
      data_len = sz;   // 0 or 0xFFFFFFFF => unknown, play until the stream ends
      break;
    } else if (!skip_bytes(s, sz + (sz & 1))) { http.end(); return false; }
  }
  if (!have_fmt || fmt_tag != 1 || bits != 16 || channels < 1 || channels > 2) {
    out.printf("ERR unsupported WAV fmt=%u ch=%u bits=%u\n", fmt_tag, channels, bits);
    http.end(); return false;
  }
  if (!set_rate(rate)) { http.end(); return false; }
  out.printf("OK play rate=%u ch=%u bytes=%u gain=%.2f\n", rate, channels, data_len, cur_gain());

  bool unknown = (data_len == 0 || data_len == 0xFFFFFFFF);
  uint32_t remaining = data_len;
  const size_t bpf = channels * 2;
  uint8_t in[512];
  int16_t pcm[512];
  uint32_t last_data = millis();
  const uint32_t limit_frames = max_ms ? (uint32_t)((uint64_t)rate * max_ms / 1000) : 0;
  uint32_t frames_played = 0;
  bool cut = false;

  while ((unknown || remaining > 0) && (s->connected() || s->available())) {
    leds_update();
    touch_poll();                                  // rotate = volume, tap = stop
    if (touch_take_tap()) { out.println("TOUCH tap: playback stopped"); stopped_by_touch = true; break; }
    const float gain = cur_gain();
    size_t avail = s->available();
    if (avail < bpf) {
      if (millis() - last_data > 3000) { out.println("ERR audio stream stalled"); break; }
      delay(1);
      continue;
    }
    size_t want = min(avail, sizeof(in));
    if (!unknown) want = min((size_t)remaining, want);
    want -= want % bpf;
    if (want == 0) break;
    size_t n = s->readBytes(in, want);
    n -= n % bpf;
    if (n == 0) continue;
    last_data = millis();
    if (!unknown) remaining -= min((uint32_t)n, remaining);

    const int16_t *src = (const int16_t *)in;
    size_t samples = n / 2, o = 0;
    int32_t peak = 0;
    if (channels == 1) {
      for (size_t i = 0; i < samples; i++) {
        int32_t v = constrain((int32_t)(src[i] * gain), -32768, 32767);
        pcm[o++] = v; pcm[o++] = v;                // duplicate to L+R
        if (abs(v) > peak) peak = abs(v);
      }
    } else {
      for (size_t i = 0; i < samples; i++) {
        int32_t v = constrain((int32_t)(src[i] * gain), -32768, 32767);
        pcm[o++] = v;
        if (abs(v) > peak) peak = abs(v);
      }
    }
    level = peak;
    size_t out_frames = o / 2;
    if (limit_frames && frames_played + out_frames >= limit_frames) {
      // Cut point is inside this chunk: truncate and fade out over <=20 ms so it doesn't click.
      size_t keep = limit_frames - frames_played;
      size_t fade = min(keep, (size_t)(rate / 50));
      for (size_t f = 0; f < fade; f++) {
        float g = (float)(fade - f) / fade;
        size_t idx = (keep - fade + f) * 2;
        pcm[idx] = (int16_t)(pcm[idx] * g);
        pcm[idx + 1] = (int16_t)(pcm[idx + 1] * g);
      }
      out_frames = keep;
      o = keep * 2;
      cut = true;
    }
    frames_played += out_frames;
    size_t written = 0;
    if (o && i2s_channel_write(tx, pcm, o * 2, &written, 1000) != ESP_OK) { out.println("ERR i2s write"); break; }
    if (cut) break;
  }
  http.end();
  level = 0;
  if (!cut) delay(POST_PLAY_MS);   // after a deliberate cut-off, the second voice jumps straight in
  return true;
}
