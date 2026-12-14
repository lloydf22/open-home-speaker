#include "audio_in.h"
#include "app_config.h"
#include "console.h"
#include "leds.h"
#include "driver/i2s_pdm.h"

// Two PDM MEMS mics (daughterboard, shared data line) on I2S port 0 (the S3 only does PDM RX there).
// Captured at PDM_RATE_HZ stereo, one channel picked (or both averaged), decimated 2:1 to MIC_SAMPLE_RATE,
// DC removed (PDM mics have a large offset) and scaled by MIC_GAIN.
static i2s_chan_handle_t rx = nullptr;
static float dc_x = 0, dc_y = 0;
static float gain_now = MIC_GAIN;
static int vad_now = VAD_THRESHOLD;
void mic_set_gain(float g) { gain_now = constrain(g, 0.25f, 64.0f); }
float mic_gain() { return gain_now; }
void mic_set_threshold(int pp) { vad_now = constrain(pp, 20, 20000); }
int mic_threshold() { return vad_now; }

bool mic_init() {
  i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  if (i2s_new_channel(&cc, nullptr, &rx) != ESP_OK) return false;
  i2s_pdm_rx_config_t pc = {};
  pc.clk_cfg = I2S_PDM_RX_CLK_DEFAULT_CONFIG(PDM_RATE_HZ);
  pc.slot_cfg = I2S_PDM_RX_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
  pc.gpio_cfg.clk = (gpio_num_t)PIN_PDM_CLK;
  pc.gpio_cfg.din = (gpio_num_t)PIN_PDM_DIN;
  if (i2s_channel_init_pdm_rx_mode(rx, &pc) != ESP_OK) return false;
  return i2s_channel_enable(rx) == ESP_OK;
}

size_t mic_read(int16_t *out_buf, size_t max, uint32_t timeout_ms) {
  static int16_t raw[1024];                                   // 512 stereo frames
  const int ratio = PDM_RATE_HZ / MIC_SAMPLE_RATE;            // 2
  size_t frames_max = min(max * ratio, sizeof(raw) / sizeof(raw[0]) / 2);
  size_t bytes = 0;
  i2s_channel_read(rx, raw, frames_max * 2 * sizeof(int16_t), &bytes, pdMS_TO_TICKS(timeout_ms));
  size_t frames = bytes / (2 * sizeof(int16_t)), n = 0;
  for (size_t i = 0; i + ratio <= frames; i += ratio) {
    float acc = 0;
    for (int k = 0; k < ratio; k++) {
      float l = raw[2 * (i + k)], r = raw[2 * (i + k) + 1];
      acc += (MIC_CHANNEL == 0) ? l : (MIC_CHANNEL == 1) ? r : 0.5f * (l + r);
    }
    float x = acc / ratio;
    dc_y = x - dc_x + 0.995f * dc_y;                          // DC blocker (cutoff ~13 Hz at 16 kHz)
    dc_x = x;
    out_buf[n++] = (int16_t)constrain(dc_y * gain_now, -32768.0f, 32767.0f);
  }
  return n;
}

int32_t peak_to_peak(const int16_t *s, size_t n) {
  if (!n) return 0;
  int32_t lo = 32767, hi = -32768;
  for (size_t i = 0; i < n; i++) { if (s[i] < lo) lo = s[i]; if (s[i] > hi) hi = s[i]; }
  return hi - lo;
}

size_t mic_record(int16_t *buf, size_t n, const int16_t *pre, size_t pre_n) {
  size_t got = 0;
  if (pre && pre_n) { got = min(pre_n, n); memcpy(buf, pre, got * sizeof(int16_t)); }
  uint32_t t0 = millis();
  while (got < n && millis() - t0 < 10000) {                  // 10 s cap: never block forever if the mic stops delivering
    leds_update();
    got += mic_read(buf + got, n - got, 100);
  }
  if (got < n) { out.printf("ERR mic delivered only %u of %u samples\n", (unsigned)got, (unsigned)n); memset(buf + got, 0, (n - got) * sizeof(int16_t)); got = n; }
  return got;
}

static int32_t last_peak = 0;
int32_t mic_last_peak() { return last_peak; }

size_t mic_record_vad(int16_t *buf, size_t max_samples, uint32_t start_timeout_ms) {
  if (!start_timeout_ms) start_timeout_ms = VAD_START_TIMEOUT;
  last_peak = 0;
  size_t got = 0;
  uint32_t start = millis(), last_speech = millis();
  bool spoke = false;
  while (got < max_samples) {
    leds_update();
    size_t n = mic_read(buf + got, max_samples - got, 100);
    if (!spoke && millis() - start > start_timeout_ms) return 0;   // checked first so an empty mic can't hang us
    if (n == 0) { if (millis() - start > 15000) return got; continue; }
    int32_t pp = peak_to_peak(buf + got, n);
    if (pp > last_peak) last_peak = pp;
    if (pp > vad_now) { last_speech = millis(); spoke = true; }
    got += n;
    if (spoke && millis() - last_speech > VAD_SILENCE_MS) break;
  }
  return got;
}

void mic_flush(uint32_t ms) {
  static int16_t tmp[256];
  uint32_t t = millis();
  while (millis() - t < ms) mic_read(tmp, 256, 10);
}
