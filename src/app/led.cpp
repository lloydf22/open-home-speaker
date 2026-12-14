#include "led.h"
#include "app_config.h"
#include "console.h"
#include <math.h>

// PCA9956B registers (NXP datasheet Rev 1.2): MODE1 00h, LEDOUT0-5 02h-07h, PWM0-23 0Ah-21h,
// PWMALL 3Fh (write only), IREFALL 40h (write only).
static const uint8_t DRV_ADDR[2] = {LED_DRV_A, LED_DRV_B};
static const uint8_t REG_MODE1 = 0x00, REG_LEDOUT0 = 0x02, REG_PWM0 = 0x0A, REG_IREF0 = 0x22, REG_PWMALL = 0x3F, REG_IREFALL = 0x40;
static const int USED_CH = 18;   // channels 0..17 on each driver are used; 18..23 are not

// From the channel log: D-number -> driver index (0 = LED_DRV_A, 1 = LED_DRV_B) and its R/G/B channels.
struct LedMap { uint8_t drv, r, g, b; };
static const LedMap MAP[LED_RING_COUNT] = {
  {1,  4,  5,  3},   // D1
  {1,  0,  1,  2},   // D2
  {0, 15, 16, 17},   // D3
  {0, 14, 13, 12},   // D4
  {0,  9, 10, 11},   // D5
  {0,  6,  7,  8},   // D6
  {0,  3,  4,  5},   // D7
  {0,  0,  1,  2},   // D8
  {1,  8,  6,  7},   // D9
  {1,  9, 11, 10},   // D10
  {1, 16, 17, 15},   // D11
  {1, 13, 14, 12},   // D12
};

struct Gain { float r, g, b; };
// Per-LED R/G/B gain (0..1 of final light output), tuned by eye on this board.
static Gain led_gain[LED_RING_COUNT] = {
  {0.80f, 0.90f, 0.95f},   // D1
  {0.90f, 1.00f, 1.00f},   // D2
  {0.60f, 0.85f, 1.00f},   // D3
  {1.00f, 1.00f, 1.00f},   // D4
  {1.00f, 0.90f, 0.90f},   // D5
  {0.60f, 0.85f, 1.00f},   // D6
  {0.90f, 1.00f, 1.00f},   // D7
  {0.60f, 0.90f, 0.70f},   // D8
  {0.60f, 0.80f, 1.00f},   // D9
  {1.00f, 1.00f, 1.00f},   // D10
  {1.00f, 1.00f, 1.00f},   // D11
  {0.70f, 0.85f, 1.00f},   // D12
};
static float wb[3] = {1.0f, 1.0f, 1.0f};   // global R/G/B gain

static TwoWire *bus = nullptr;
static uint8_t pwm[2][USED_CH];
static uint8_t gamma_lut[256];
static float bright = LED_BRIGHTNESS;
static bool use_ai = false;
static bool ready = false;

enum Mode { M_OFF, M_RAINBOW, M_WHITE, M_SWEEP };
static Mode mode = M_OFF;

static void build_lut() {
  for (int i = 0; i < 256; i++) {
    float v = powf(i / 255.0f, 2.2f) * bright * 255.0f;   // gamma so fades look even
    gamma_lut[i] = (uint8_t)constrain((int)(v + 0.5f), 0, 255);
  }
}

static bool wr(uint8_t a, uint8_t reg, uint8_t val) {
  bus->beginTransmission(a);
  bus->write(reg);
  bus->write(val);
  return bus->endTransmission() == 0;
}

static bool rd(uint8_t a, uint8_t reg, uint8_t &val) {
  bus->beginTransmission(a);
  bus->write(reg);
  if (bus->endTransmission(false) != 0) return false;
  if (bus->requestFrom((int)a, 1) != 1) return false;
  val = bus->read();
  return true;
}

// Write n bytes starting at PWM0. With the auto-increment flag (control byte bit7) and MODE1
// AI1:AI0 = 00 the register pointer advances itself: one transaction updates a whole driver.
static bool wr_pwm(uint8_t a, const uint8_t *data, int n) {
  if (use_ai) {
    bus->beginTransmission(a);
    bus->write(0x80 | REG_PWM0);
    bus->write(data, n);
    return bus->endTransmission() == 0;
  }
  bool ok = true;
  for (int i = 0; i < n; i++) ok &= wr(a, REG_PWM0 + i, data[i]);
  return ok;
}

// Register setup for both drivers. Safe to repeat; needed again if a driver was reset (RESET glitch, brownout).
static bool init_regs() {
  bool ok = true;
  for (int d = 0; d < 2; d++) {
    uint8_t a = DRV_ADDR[d];
    ok &= wr(a, REG_MODE1, 0x80);       // normal mode, no auto-increment bits, clear SUB1/ALLCALL
    delay(2);
    ok &= wr(a, REG_IREFALL, LED_IREF);
    for (int i = 0; i < 6; i++) ok &= wr(a, REG_LEDOUT0 + i, 0xAA);   // individual PWM control
    ok &= wr(a, REG_PWMALL, 0x00);
  }
  return ok;
}

bool led_begin(TwoWire &wire) {
  bus = &wire;
  build_lut();
  if (!init_regs()) return false;

  // Self-test the block write: send 1..18 (almost invisible), read the ends back.
  use_ai = true;
  uint8_t t[USED_CH];
  for (int i = 0; i < USED_CH; i++) t[i] = i + 1;
  uint8_t first = 0, last = 0;
  use_ai = wr_pwm(DRV_ADDR[0], t, USED_CH) && rd(DRV_ADDR[0], REG_PWM0, first) &&
           rd(DRV_ADDR[0], REG_PWM0 + USED_CH - 1, last) && first == 1 && last == USED_CH;

  led_clear();
  led_show();
  ready = true;
  return true;
}

void led_set(int led, uint8_t r, uint8_t g, uint8_t b) {
  if (led < 1 || led > LED_RING_COUNT) return;
  const LedMap &m = MAP[led - 1];
  const Gain &k = led_gain[led - 1];
  // Gains scale the final light output (after gamma), so 0.8 really means 80% light.
  pwm[m.drv][m.r] = (uint8_t)constrain((int)(gamma_lut[r] * wb[0] * k.r + 0.5f), 0, 255);
  pwm[m.drv][m.g] = (uint8_t)constrain((int)(gamma_lut[g] * wb[1] * k.g + 0.5f), 0, 255);
  pwm[m.drv][m.b] = (uint8_t)constrain((int)(gamma_lut[b] * wb[2] * k.b + 0.5f), 0, 255);
}

void led_fill(uint8_t r, uint8_t g, uint8_t b) {
  for (int i = 1; i <= LED_RING_COUNT; i++) led_set(i, r, g, b);
}
void led_clear() { memset(pwm, 0, sizeof(pwm)); }
bool led_show() {
  bool ok = true;
  for (int d = 0; d < 2; d++) ok &= wr_pwm(DRV_ADDR[d], pwm[d], USED_CH);
  return ok;
}

// Bus recovery: release the I2C peripheral, clock SCL up to 9 times so a device that is stuck mid-byte lets go of SDA,
// send a STOP, then restart the peripheral and re-initialise both LED drivers (they may have been reset).
static bool i2c_recover_and_reinit() {
  bus->end();
  pinMode(PIN_I2C_SDA, INPUT_PULLUP);
  pinMode(PIN_I2C_SCL, OUTPUT);
  digitalWrite(PIN_I2C_SCL, HIGH);
  for (int i = 0; i < 9 && digitalRead(PIN_I2C_SDA) == LOW; i++) {
    digitalWrite(PIN_I2C_SCL, LOW);  delayMicroseconds(10);
    digitalWrite(PIN_I2C_SCL, HIGH); delayMicroseconds(10);
  }
  pinMode(PIN_I2C_SDA, OUTPUT);                      // STOP condition: SDA low -> high while SCL is high
  digitalWrite(PIN_I2C_SDA, LOW);  delayMicroseconds(10);
  digitalWrite(PIN_I2C_SCL, HIGH); delayMicroseconds(10);
  digitalWrite(PIN_I2C_SDA, HIGH); delayMicroseconds(10);
  bool sda_ok = digitalRead(PIN_I2C_SDA) == HIGH, scl_ok = digitalRead(PIN_I2C_SCL) == HIGH;
  bus->begin(PIN_I2C_SDA, PIN_I2C_SCL, I2C_HZ);
  out.printf("I2C recovery: SDA %s, SCL %s after clocking. ", sda_ok ? "high" : "STUCK LOW", scl_ok ? "high" : "STUCK LOW");
  ready = false;
  bool ok = led_begin(*bus);
  out.println(ok ? "LED drivers answered and were re-initialised." : "LED drivers still do not answer: check power (3V3/5V) and the SDA/SCL wires.");
  return ok;
}

void led_set_brightness(float scale) { bright = constrain(scale, 0.0f, 1.0f); build_lut(); }
void led_set_balance(float r, float g, float b) { wb[0] = r; wb[1] = g; wb[2] = b; }
void led_set_led_balance(int led, float r, float g, float b) {
  if (led < 1 || led > LED_RING_COUNT) return;
  led_gain[led - 1] = {constrain(r, 0.0f, 1.0f), constrain(g, 0.0f, 1.0f), constrain(b, 0.0f, 1.0f)};
}
void led_get_led_balance(int led, float o[3]) {
  if (led < 1 || led > LED_RING_COUNT) return;
  o[0] = led_gain[led - 1].r; o[1] = led_gain[led - 1].g; o[2] = led_gain[led - 1].b;
}
bool led_uses_autoincrement() { return use_ai; }

// ---- Rainbow: hue spread evenly around the ring, rotating clockwise ----
static void hue_to_rgb(float h, uint8_t &r, uint8_t &g, uint8_t &b) {   // full saturation and value
  float x = 1.0f - fabsf(fmodf(h / 60.0f, 2.0f) - 1.0f);
  float rr, gg, bb;
  switch ((int)(h / 60.0f) % 6) {
    case 0:  rr = 1; gg = x; bb = 0; break;
    case 1:  rr = x; gg = 1; bb = 0; break;
    case 2:  rr = 0; gg = 1; bb = x; break;
    case 3:  rr = 0; gg = x; bb = 1; break;
    case 4:  rr = x; gg = 0; bb = 1; break;
    default: rr = 1; gg = 0; bb = x; break;
  }
  r = (uint8_t)(rr * 255.0f + 0.5f); g = (uint8_t)(gg * 255.0f + 0.5f); b = (uint8_t)(bb * 255.0f + 0.5f);
}

// ---- Channel sweep: one channel at a time, prints (driver address, channel) like the mapping run ----
static const uint8_t SWEEP_PWM = 0x4D;          // ~30% duty
static const uint32_t SWEEP_ON_MS = 2000, SWEEP_GAP_MS = 250;
static int sw_step = 0, sw_phase = 0;           // phase: 0 = start channel, 1 = on, 2 = gap
static uint32_t sw_t = 0;

static void sweep_off_now() {                    // all 24 channels on both drivers, incl. unused ones
  for (int d = 0; d < 2; d++) wr(DRV_ADDR[d], REG_PWMALL, 0x00);
}

static void sweep_step(uint32_t now) {
  int d = sw_step / 24, ch = sw_step % 24;
  if (sw_phase == 0) {
    out.printf("(0x%02X, %02d)  ON   [PWM%d reg 0x%02X]\n", DRV_ADDR[d], ch, ch, REG_PWM0 + ch);
    wr(DRV_ADDR[d], REG_PWM0 + ch, SWEEP_PWM);
    sw_phase = 1; sw_t = now;
  } else if (sw_phase == 1 && now - sw_t >= SWEEP_ON_MS) {
    wr(DRV_ADDR[d], REG_PWM0 + ch, 0x00);
    sw_phase = 2; sw_t = now;
  } else if (sw_phase == 2 && now - sw_t >= SWEEP_GAP_MS) {
    sw_phase = 0;
    if (++sw_step >= 48) {
      out.println("sweep complete");
      mode = M_OFF;
    }
  }
}

bool led_effect_running() { return mode != M_OFF; }

void led_watchdog() {
  static uint32_t last_check = 0;
  uint32_t now = millis();
  if (!ready || now - last_check < 1000) return;
  last_check = now;
  for (int d = 0; d < 2; d++) {
    uint8_t v = 0;
    if (rd(DRV_ADDR[d], REG_IREF0, v) && v != LED_IREF) {
      out.printf("LEDs: driver 0x%02X had been reset (IREF read 0x%02X). Re-initialising both drivers.\n", DRV_ADDR[d], v);
      init_regs();
      break;
    }
  }
}

void led_update() {
  static uint32_t last = 0;
  if (!ready || mode == M_OFF) return;          // off = no I2C traffic at all
  uint32_t now = millis();
  static uint32_t last_check = 0;
  if (mode != M_SWEEP && now - last_check >= 1000) {   // watchdog: IREF is 0x00 after a driver reset, so the ring would be dark
    last_check = now;
    for (int d = 0; d < 2; d++) {
      uint8_t v = 0;
      if (rd(DRV_ADDR[d], REG_IREF0, v) && v != LED_IREF) {
        out.printf("LEDs: driver 0x%02X had been reset (IREF read 0x%02X). Re-initialising both drivers.\n", DRV_ADDR[d], v);
        init_regs();
        break;
      }
    }
  }
  if (mode == M_SWEEP) { sweep_step(now); return; }
  if (now - last < 16) return;                  // ~60 fps
  last = now;
  if (mode == M_RAINBOW) {
    // (now % period) keeps the phase exact forever (no float drift after days of uptime).
    float base = (now % RAINBOW_PERIOD_MS) * 360.0f / RAINBOW_PERIOD_MS;
    for (int pos = 0; pos < LED_RING_COUNT; pos++) {
      uint8_t r, g, b;
      hue_to_rgb(fmodf(base + 720.0f - pos * (360.0f / LED_RING_COUNT), 360.0f), r, g, b);
      led_set(led_clockwise(pos), r, g, b);
    }
  } else {
    led_fill(255, 255, 255);                    // white: compare tint between LEDs
  }
  static int fails = 0;
  if (led_show()) { fails = 0; return; }
  if (++fails >= 5) {                           // don't hammer a dead bus 60 times a second
    fails = 0;
    mode = M_OFF;
    out.println("LEDs: the I2C writes keep failing, so the animation is stopped. Check the SDA/SCL wires and the 3V3/5V supplies,");
    out.println("      then type 'leds reinit' (recovers the bus and re-initialises the drivers) or reset the board.");
  }
}

static void start_mode(Mode m, const char *msg) {
  if (!ready) { out.println("ERR LED drivers did not answer at boot, check wiring/power"); return; }
  init_regs();                                   // drivers may have been reset since boot: set them up again
  sweep_off_now();                               // clean slate (also clears channels 18-23)
  led_clear();
  mode = m;
  sw_step = sw_phase = 0;
  out.println(msg);
}

void led_debug(const String &args) {
  String a = args, rest;
  int sp = a.indexOf(' ');
  String sub = sp > 0 ? a.substring(0, sp) : a;
  if (sp > 0) rest = a.substring(sp + 1);

  if (sub == "" || sub == "on" || sub == "rainbow") start_mode(M_RAINBOW, "LEDs: rainbow (clockwise). 'leds off' to stop.");
  else if (sub == "white") start_mode(M_WHITE, "LEDs: all white (compare tint; tune with 'leds bal'). 'leds off' to stop.");
  else if (sub == "sweep") start_mode(M_SWEEP, "LEDs: channel sweep, 2 s per channel, 48 channels, ~110 s. 'leds off' to abort.");
  else if (sub == "reinit") {
    mode = M_OFF;
    i2c_recover_and_reinit();
  } else if (sub == "off") {
    if (ready) { sweep_off_now(); led_clear(); }
    mode = M_OFF;
    out.println("LEDs off (no I2C traffic).");
  } else if (sub == "bright") {
    float v = constrain(rest.toFloat() / 100.0f, 0.0f, 1.0f);
    led_set_brightness(v);
    out.printf("OK brightness %.0f%%\n", v * 100);
  } else if (sub == "bal") {
    int n; float r, g, b;
    if (sscanf(rest.c_str(), "%d %f %f %f", &n, &r, &g, &b) == 4 && n >= 1 && n <= LED_RING_COUNT) {
      led_set_led_balance(n, r, g, b);
      out.printf("OK D%d balance %.2f %.2f %.2f\n", n, r, g, b);
    } else out.println("ERR usage: leds bal <1-12> <r> <g> <b>   (gains 0..1)");
  } else if (sub == "gbal") {
    float r, g, b;
    if (sscanf(rest.c_str(), "%f %f %f", &r, &g, &b) == 3) {
      led_set_balance(r, g, b);
      out.printf("OK global balance %.2f %.2f %.2f\n", r, g, b);
    } else out.println("ERR usage: leds gbal <r> <g> <b>");
  } else if (sub == "bals") {
    for (int i = 1; i <= LED_RING_COUNT; i++) {
      float k[3];
      led_get_led_balance(i, k);
      out.printf("D%-2d  %.2f %.2f %.2f\n", i, k[0], k[1], k[2]);
    }
  } else out.println("leds [rainbow|white|sweep|off|reinit|bright N|bal n r g b|gbal r g b|bals]");
}
