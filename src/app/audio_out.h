#pragma once
#include <Arduino.h>

bool spk_init();
// Streams a 16-bit PCM WAV (mono or stereo, any rate) from an http URL to the amp.
// Blocks until finished. Returns true if audio was played.
// max_ms > 0: stop (with a short fade) after that much audio, to be cut off by an interruption.
bool spk_play_url(const String &url, uint32_t max_ms = 0);
// Recent output peak (0..32767), used by the LEDs to follow the voice.
int32_t spk_level();
// Volume 0..1 (output gain = PLAYBACK_MAX_GAIN * volume). Rotating the touch ring changes it.
void spk_set_volume(float v);
float spk_volume();
uint32_t spk_volume_changed_ms();   // millis() of the last change (the ring shows the level for a moment)
bool spk_stopped_by_touch();      // the last clip was ended by a tap on the ring
