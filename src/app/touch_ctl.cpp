#include "touch_ctl.h"
#include "app_config.h"
#include "console.h"
#include "audio_out.h"
#include <Wire.h>
#include <math.h>

static TwoWire *bus = nullptr;
static bool awake = false, logging = false;
static bool down = false, rotating = false, tap_flag = false;
static uint32_t down_ms = 0, last_hb = 0;
static float prev_ang = 0, cur_ang = 0, travel = 0;
static int light = -1;

static bool reg_read(uint8_t reg, uint8_t &v) {          // writes ONE pointer byte, then reads one byte
  bus->beginTransmission(TOUCH_ADDR);
  bus->write(reg);
  if (bus->endTransmission(false) != 0) return false;
  if (bus->requestFrom((int)TOUCH_ADDR, 1) != 1) return false;
  v = bus->read();
  return true;
}

static int block_read(uint8_t start, uint8_t *buf, int n) {   // one transaction: pointer write, repeated START, n bytes
  bus->beginTransmission(TOUCH_ADDR);
  bus->write(start);
  if (bus->endTransmission(false) != 0) return 0;
  int got = bus->requestFrom((int)TOUCH_ADDR, n);
  for (int i = 0; i < got; i++) buf[i] = bus->read();
  return got;
}

// Same sequence the original main board uses: reg 0x0B reads 0x83 (power-up default) -> write 0x08 -> it then reads 0x00.
static bool wake_controller() {
  uint8_t v = 0;
  if (!reg_read(0x0B, v)) return false;
  if (v != 0x00) {
    bus->beginTransmission(TOUCH_ADDR);
    bus->write((uint8_t)0x0B);
    bus->write((uint8_t)0x08);
    if (bus->endTransmission() != 0) return false;
    delay(120);
    if (!reg_read(0x0B, v) || v != 0x00) return false;
  }
  return true;
}

bool touch_begin(TwoWire &wire) {
  bus = &wire;
  pinMode(PIN_INTREQ, INPUT_PULLUP);   // open-drain, active low; the main board's pull-up is not there
  awake = wake_controller();
  last_hb = millis();
  return awake;
}

static void on_frame(const uint8_t *b) {
  uint16_t A = b[2] | (b[3] << 8), B = b[4] | (b[5] << 8), L = b[8] | (b[9] << 8);
  light = L;
  uint32_t now = millis();
  if (A == 0) {                                          // no finger
    if (down) {
      down = false;
      if (!rotating && now - down_ms < TAP_MAX_MS && fabsf(travel) < TAP_MAX_TRAVEL_DEG) {
        tap_flag = true;
        if (logging) out.printf("[%lu] TAP\n", now);
      } else if (logging) out.printf("[%lu] UP after %lu ms, travel %+.0f deg\n", now, (unsigned long)(now - down_ms), travel);
      rotating = false;
    }
    return;
  }
  float da = (float)A - TOUCH_CENTER_A, db = (float)B - TOUCH_CENTER_B;
  float ang = atan2f(db, da) * 180.0f / (float)M_PI + TOUCH_ANGLE_OFFSET;
  while (ang < 0) ang += 360.0f;
  while (ang >= 360.0f) ang -= 360.0f;
  cur_ang = ang;
  if (!down) {
    down = true; rotating = false; down_ms = now; travel = 0; prev_ang = ang;
    if (logging) out.printf("[%lu] DOWN @ %.0f deg\n", now, ang);
    return;
  }
  float d = ang - prev_ang;
  if (d > 180.0f) d -= 360.0f;
  if (d < -180.0f) d += 360.0f;
  prev_ang = ang;
  travel += d;
  if (!rotating && fabsf(travel) >= ROTATE_START_DEG) { rotating = true; d = travel; }   // include the dead-band distance once
  if (rotating) {                                        // one full turn = full volume range
    spk_set_volume(spk_volume() + d / 360.0f);
    if (logging) out.printf("[%lu] ROTATE %+.1f deg -> volume %.2f\n", now, d, spk_volume());
  }
}

void touch_poll() {
  if (!bus || !awake) return;
  uint32_t now = millis();
  if (digitalRead(PIN_INTREQ) == LOW) {                 // an event is waiting; the 10-byte read clears it
    uint8_t b[10];
    if (block_read(0x00, b, 10) == 10) on_frame(b);
  }
  if (now - last_hb >= 2000) {                          // heartbeat as the main board does; re-wake if the chip was reset
    last_hb = now;
    uint8_t v = 0;
    if (reg_read(0x0B, v) && v == 0x83) { out.println("TOUCH: controller was reset, re-initialising"); wake_controller(); }
  }
}

bool touch_take_tap() { bool t = tap_flag; tap_flag = false; return t; }
bool touch_active() { return down; }
float touch_angle() { return cur_ang; }
int touch_light() { return light; }

void touch_debug(const String &args) {
  if (args == "log on" || args == "log") { logging = true; out.println("TOUCH: logging events ('touch log off' to stop)"); }
  else if (args == "log off") { logging = false; out.println("TOUCH: log off"); }
  else out.printf("TOUCH: %s, light=%d, volume=%.2f, finger=%s\n", awake ? "awake" : "NOT answering", light, spk_volume(), down ? "down" : "up");
}
