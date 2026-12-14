#include "leds.h"
#include "app_config.h"
#include "audio_out.h"
#include "touch_ctl.h"
#include "led.h"
#include <math.h>

// Status animations on the 12-LED daughterboard ring (low-level driver in led.cpp).
// Ring position p = 0..11 runs clockwise from the top: D12 is at the top, D3 right, D6 bottom, D9 left
// (viewed from the top), so position p -> LED number (p == 0 ? 12 : p).
static LedMode mode = LedMode::BOOT;
static uint32_t last_frame = 0;
static float dim_scale = 1.0f, dim_applied = -1.0f;

static inline int led_at(int p) { p = ((p % 12) + 12) % 12; return p == 0 ? 12 : p; }
static void px(int p, float r, float g, float b, float k = 1.0f) {
  led_set(led_at(p), (uint8_t)constrain(r * k, 0.0f, 255.0f), (uint8_t)constrain(g * k, 0.0f, 255.0f), (uint8_t)constrain(b * k, 0.0f, 255.0f));
}
static void all(float r, float g, float b, float k = 1.0f) { for (int p = 0; p < 12; p++) px(p, r, g, b, k); }
static const uint8_t ACCENT_R = 0, ACCENT_G = 150, ACCENT_B = 255;   // accent blue

void leds_init() {}                     // the ring driver is started from setup() once I2C is up
void leds_set(LedMode m) { mode = m; }
LedMode leds_mode() { return mode; }

bool leds_set_by_name(const String &n) {
  if (n == "boot") mode = LedMode::BOOT;
  else if (n == "ready") mode = LedMode::READY;
  else if (n == "idle") mode = LedMode::IDLE;
  else if (n == "wake") mode = LedMode::WAKE_CHECK;
  else if (n == "listening") mode = LedMode::LISTENING;
  else if (n == "thinking") mode = LedMode::THINKING;
  else if (n == "main") mode = LedMode::SPEAKING_MAIN;
  else if (n == "alt") mode = LedMode::SPEAKING_ALT;
  else if (n == "error") mode = LedMode::ERROR;
  else return false;
  return true;
}

// Ambient light dimming: scale 1 in a lit room, down to LIGHT_MIN_SCALE in the dark (smoothed so it never flickers).
static void update_dimming() {
#if AUTO_DIM
  int L = touch_light();
  if (L < 0) return;
  float t = constrain((float)(L - LIGHT_DARK) / (float)(LIGHT_BRIGHT - LIGHT_DARK), 0.0f, 1.0f);
  float target = LIGHT_MIN_SCALE + (1.0f - LIGHT_MIN_SCALE) * t;
  dim_scale += (target - dim_scale) * 0.05f;
  if (fabsf(dim_scale - dim_applied) > 0.03f) { led_set_brightness(LED_BRIGHTNESS * dim_scale); dim_applied = dim_scale; }
#endif
}

void leds_update() {
  led_watchdog();
  if (led_effect_running()) { led_update(); return; }   // a 'leds rainbow/white/sweep' debug effect owns the ring
  uint32_t now = millis();
  if (now - last_frame < 40) return;    // ~25 fps (each frame is two I2C block writes)
  last_frame = now;
  update_dimming();
  float t = now / 1000.0f;
  float pulse = 0.5f + 0.5f * sinf(t * 2.0f * PI * 1.2f);
  led_clear();

  if (now - spk_volume_changed_ms() < 1500 && spk_volume_changed_ms() != 0) {     // volume overlay: lit LEDs clockwise from the top
    int n = (int)lroundf(spk_volume() * 12.0f);
    for (int p = 0; p < n; p++) px(p, 0, 160, 255);
    if (n == 0) px(0, 40, 40, 40);                                                 // muted: one dim dot at the top
    led_show();
    return;
  }

  switch (mode) {
    case LedMode::BOOT:                 // solid, so it still looks right while a blocking server request freezes the frame
      all(255, 180, 0, 0.6f);
      break;
    case LedMode::READY:
      all(0, 255, 0, 0.6f);
      break;
    case LedMode::IDLE:                 // off (a touch still shows the finger dot below)
      break;
    case LedMode::WAKE_CHECK:           // stays dark: the ring only lights (blue) once the wake word is confirmed
      break;
    case LedMode::LISTENING:
      all(ACCENT_R, ACCENT_G, ACCENT_B, 0.35f + 0.65f * pulse);
      break;
    case LedMode::THINKING: {           // a comet circling clockwise, about one turn per second
      int p = (now / 80) % 12;
      const float tail[] = {1.0f, 0.65f, 0.40f, 0.22f, 0.10f};
      for (int i = 0; i < 5; i++) px(p - i, ACCENT_R, ACCENT_G, ACCENT_B, tail[i]);
      break;
    }
    case LedMode::SPEAKING_MAIN:
    case LedMode::SPEAKING_ALT: {
      static float smooth = 0.2f;
      float target = constrain(spk_level() / 10000.0f, 0.15f, 1.0f);
      smooth = smooth * 0.7f + target * 0.3f;
      bool blue = (mode == LedMode::SPEAKING_MAIN);
      all(blue ? 0 : 255, blue ? 90 : 120, blue ? 255 : 0, smooth);
      break;
    }
    case LedMode::ERROR:
      if ((now / 250) % 2 == 0) all(255, 0, 0);
      break;
  }
  if (touch_active() && mode == LedMode::IDLE) px((int)lroundf(touch_angle() / 30.0f), 0, 160, 255);   // finger follower
  led_show();
}
