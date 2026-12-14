#pragma once
// Serial console: output goes to BOTH USB ports (native USB and UART), whichever is plugged in.
#include <Arduino.h>

class Tee : public Print {
 public:
  size_t write(uint8_t c) override;
  size_t write(const uint8_t *b, size_t n) override;
};
extern Tee out;   // use out.printf(...) / out.println(...)

void console_begin();
// Reads typed lines from either port and calls handler(line) on Enter.
void console_poll(void (*handler)(const String &));
