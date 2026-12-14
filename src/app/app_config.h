#pragma once
// ALL tunables for the firmware live here (pins, server, audio, LEDs).
// Forbidden on ESP32-S3-N16R8: GPIO35/36/37 (Octal PSRAM), 0/3/45/46 (strapping),
// 19/20 (native USB).
#include <Arduino.h>
#if !__has_include("secrets.h")
#error "Copy src/app/secrets.example.h to src/app/secrets.h and fill it in"
#endif
#include "secrets.h"

// ---- Server ----
#define SERVER_PORT        5000
#define SERVER_BASE        "http://" SERVER_HOST ":5000"
#define URL_STATUS         SERVER_BASE "/api/status"
#define URL_TELEMETRY      SERVER_BASE "/api/telemetry"
#define URL_WAKE_CHECK     SERVER_BASE "/api/wake_check"
#define URL_STREAM_AUDIO   SERVER_BASE "/api/stream_audio"
#define URL_ASK            SERVER_BASE "/api/ask"
#define URL_CHIME          SERVER_BASE "/api/chime"

// ---- Speaker (MAX98357A) on I2S port 1; the PDM mics need port 0 ----
#define PIN_SPK_BCLK       4
#define PIN_SPK_LRC        5
#define PIN_SPK_DIN        6

// ---- Google Home daughterboard (650-00987-01) ----
#define PIN_I2C_SDA        11      // -> TP10: LED drivers (0x15, 0x17) and touch controller (0x12)
#define PIN_I2C_SCL        12      // -> TP8
#define I2C_HZ             100000
#define PIN_PDM_CLK        13      // -> TP5 (PDM_CLK1)
#define PIN_PDM_DIN        14      // <- TP6 (PDM_D0), both mics share it
#define PIN_INTREQ         42      // <- TP9, touch controller interrupt (active low, open drain)
#define LED_DRV_A          0x15
#define LED_DRV_B          0x17
#define LED_IREF           0x40
#define LED_BRIGHTNESS     0.5f    // global cap 0..1 (the ambient light sensor dims below this)
#define RAINBOW_PERIOD_MS  6000
#define TOUCH_ADDR         0x12

// Touch angle calibration (see docs/hardware.md): angle = atan2(B - CENTER_B, A - CENTER_A) + OFFSET, 0 = 12 o'clock, clockwise.
#define TOUCH_CENTER_A      141.5f
#define TOUCH_CENTER_B      179.5f
#define TOUCH_ANGLE_OFFSET  56.6f
#define TAP_MAX_MS          350    // a touch shorter than this that barely moves is a tap
#define TAP_MAX_TRAVEL_DEG  25.0f
#define ROTATE_START_DEG    15.0f  // drag this far before it counts as a rotation (volume)

// ---- Ambient light (reported by the touch controller, regs 08:09) ----
#define AUTO_DIM            1      // 1 = ring brightness follows room light
#define LIGHT_DARK          200    // at or below this reading: dimmest
#define LIGHT_BRIGHT        800    // at or above: full brightness
#define LIGHT_MIN_SCALE     0.30f  // dimmest = this fraction of LED_BRIGHTNESS

// ---- Speaker ----
#define SPK_DEFAULT_RATE   22050   // reconfigured to each WAV's real rate
// Output gain = PLAYBACK_MAX_GAIN * volume (volume 0..1, rotate the ring). Server WAVs peak near full scale,
// so keep MAX_GAIN and the default modest for a 4-ohm speaker on USB power. Default 0.70 -> gain 0.35.
#define PLAYBACK_MAX_GAIN  0.50f   // ceiling at full rotation; raise only once the 5 V supply is proven solid
#define DEFAULT_VOLUME     0.70f
#define POST_PLAY_MS       400     // pause after playback so the mic won't hear the tail

// ---- Microphones (2x PDM, I2S port 0) ----
#define PDM_RATE_HZ        32000   // PDM clock is about 64x this; decimated 2:1 to MIC_SAMPLE_RATE
#define MIC_SAMPLE_RATE    16000
#define MIC_CHANNEL        0       // 0 = left (change if your other mic is quieter), 1 = right, 2 = average of both
#define MIC_GAIN           6.0f    // software gain after DC removal. Tune live with 'gain <x>'
#define VAD_THRESHOLD      150     // peak-to-peak on int16 samples, AFTER gain. Tune live with 'vad <n>'
#define WAKE_SECS          2
#define PROMPT_SECS        8
#define VAD_SILENCE_MS     1400    // end of prompt after this much quiet
#define VAD_START_TIMEOUT  5000    // after the wake word: give up if nothing is said within this time
#define TAP_LISTEN_TIMEOUT 7000    // after a tap on the ring: more time, you start from silence

#define WAKE_SAMPLES       ((size_t)MIC_SAMPLE_RATE * WAKE_SECS)
#define PROMPT_SAMPLES     ((size_t)MIC_SAMPLE_RATE * PROMPT_SECS)

// ---- Misc ----
#define WIFI_TIMEOUT_MS    20000
#define ENABLE_TELEMETRY   0       // 1 = POST {muted, als} to /api/telemetry (als = touch controller light reading)
#define TELEMETRY_MS       30000
#define SERIAL_BAUD        115200
