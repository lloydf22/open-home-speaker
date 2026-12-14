#pragma once
// Central config: pins + audio parameters for speaker bring-up.
// ESP32-S3-N16R8: never use GPIO35/36/37 (Octal PSRAM), avoid 0/3/45/46 (strapping),
// 19/20 (native USB).

// ---- MAX98357A I2S pins ----
#define PIN_I2S_BCLK 4
#define PIN_I2S_LRC  5
#define PIN_I2S_DIN  6

// SD (shutdown/mode) pin. -1 = not wired (module SD floating).
// On the common breakout SD is pulled up through ~1M => amp ON, output = (L+R)/2.
// We send identical L/R, so that is exactly the signal we want.
// Set to 18 only if you actually wire SD to GPIO18.
#define PIN_AMP_SD   (-1)

// ---- Audio parameters ----
#define AUDIO_SAMPLE_RATE   16000   // Hz
#define AUDIO_BITS          16      // bits per sample (I2S slot width)
#define AUDIO_CHUNK_FRAMES  256     // frames generated per write (~16 ms at 16 kHz)

// Amplitude limits (0..1 of full scale). Hard cap protects the 4-ohm speaker and
// USB 5V rail. Raise MAX_AMPLITUDE deliberately, not by accident.
#define DEFAULT_AMPLITUDE   0.10f
#define MAX_AMPLITUDE       0.50f

#define DEFAULT_TONE_HZ     440.0f
#define FADE_MS             5       // fade in/out per segment to avoid clicks/pops

#define MIN_FREQ_HZ         20.0f
#define MAX_FREQ_HZ         (AUDIO_SAMPLE_RATE / 2.0f - 100.0f)
#define MAX_DURATION_MS     30000

#define SERIAL_BAUD         115200

// Auto-play: when idle, play the chime every AUTO_PLAY_MS (first one at boot).
// Set to 0 to disable and use serial commands only.
#define AUTO_PLAY_MS        3000

// Heartbeat line printed while idle ("HB ..."). Set to 0 to disable.
#define HEARTBEAT_MS        3000
