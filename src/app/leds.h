#pragma once
#include <Arduino.h>

enum class LedMode {
  BOOT,               // solid yellow       - starting / connecting to the server
  READY,              // solid green        - connected (shown briefly at startup)
  IDLE,               // off                - waiting for speech
  WAKE_CHECK,         // off                - verifying wake phrase
  LISTENING,          // blue pulse         - recording your prompt
  THINKING,           // accent-blue circle - server working
  SPEAKING_MAIN,  // BLUE, follows voice level
  SPEAKING_ALT,    // AMBER, follows voice level
  ERROR               // red blink
};

void leds_init();
void leds_set(LedMode m);
LedMode leds_mode();
bool leds_set_by_name(const String &name);   // for the serial "led" command
void leds_update();                          // call often; self-throttled to ~30 fps
