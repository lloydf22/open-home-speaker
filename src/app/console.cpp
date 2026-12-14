#include "console.h"
#include "app_config.h"

Tee out;
size_t Tee::write(uint8_t c) { Serial.write(c); Serial0.write(c); return 1; }
size_t Tee::write(const uint8_t *b, size_t n) { Serial.write(b, n); Serial0.write(b, n); return n; }

void console_begin() {
  Serial.begin(SERIAL_BAUD);
  Serial0.begin(SERIAL_BAUD);
  uint32_t t = millis();
  while (!Serial && millis() - t < 5000) delay(10);   // native USB: wait for the monitor
  delay(300);
}

void console_poll(void (*handler)(const String &)) {
  static String line;
  while (Serial.available() || Serial0.available()) {
    char c = Serial.available() ? Serial.read() : Serial0.read();
    if (c == '\n' || c == '\r') { handler(line); line = ""; }
    else if (c >= 32 && c <= 126 && line.length() < 200) line += c;   // printable ASCII only
  }
}
