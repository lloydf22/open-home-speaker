#pragma once
// Touch ring + ambient light, via the daughterboard's controller at I2C 0x12 (see docs/hardware.md).
// Rotating a finger around the ring changes the speaker volume; a short tap sets a flag the app consumes.
#include <Arduino.h>
#include <Wire.h>

bool touch_begin(TwoWire &wire);    // wakes the controller (write 0x08 to reg 0x0B); false if it does not answer
void touch_poll();                  // call often; reads a frame only when INTREQ is low (cheap otherwise)
bool touch_take_tap();              // true once per tap
bool touch_active();                // a finger is on the ring
float touch_angle();                // degrees, 0 = 12 o'clock, clockwise (valid while active)
int touch_light();                  // ambient light reading (about 1000 indoors, 2500+ in torchlight), -1 = none yet
void touch_debug(const String &args);   // "touch log on|off" prints every event; "touch" shows state
