#pragma once
// 12-LED RGB ring on a Google Home (2016) top daughterboard, via 2x PCA9956B.
// LED numbers match the board silkscreen: D1..D12. Colours are 0..255.
#include <Arduino.h>
#include <Wire.h>

#define LED_RING_COUNT 12

// Silkscreen numbers D1..D12 run COUNTER-clockwise viewed from the component side (D1 top).
// pos 0..11 -> LED number, stepping clockwise: D1, D12, D11, ... D2.
static inline int led_clockwise(int pos) {
  return (((-pos) % LED_RING_COUNT) + LED_RING_COUNT) % LED_RING_COUNT + 1;
}

bool led_begin(TwoWire &wire);          // starts both drivers; true if both answered
void led_update();                      // call every loop; runs whichever LED mode is active

// Low-level API (buffered; led_show() sends it)
void led_set(int led /*1..12*/, uint8_t r, uint8_t g, uint8_t b);
void led_fill(uint8_t r, uint8_t g, uint8_t b);
void led_clear();
bool led_show();                         // false if the I2C write failed
void led_set_brightness(float scale);   // global cap 0..1
void led_set_balance(float r, float g, float b);
void led_set_led_balance(int led, float r, float g, float b);
void led_get_led_balance(int led, float out[3]);
bool led_uses_autoincrement();
bool led_effect_running();             // a 'leds rainbow|white|sweep' debug effect is active (the app should not draw)
void led_watchdog();                    // call often: once a second checks the drivers were not reset and re-initialises them

// Terminal: "leds <args>". No args = rainbow.
//   rainbow | white | sweep | off | reinit | bright <0-100> | bal <n> <r> <g> <b> | gbal <r> <g> <b> | bals
void led_debug(const String &args);
