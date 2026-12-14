#pragma once
#include <Arduino.h>

bool mic_init();
// Read up to `max` mono int16 samples (one DMA chunk). Returns samples read (0 on timeout).
size_t mic_read(int16_t *out, size_t max, uint32_t timeout_ms);
// Fixed-length capture. `pre` (optional) is copied to the start (the chunk that tripped VAD).
size_t mic_record(int16_t *buf, size_t n, const int16_t *pre = nullptr, size_t pre_n = 0);
// Capture until silence or max_samples. Returns 0 if nobody spoke.
size_t mic_record_vad(int16_t *buf, size_t max_samples, uint32_t start_timeout_ms = 0);   // 0 = VAD_START_TIMEOUT
int32_t mic_last_peak();   // loudest peak-to-peak chunk seen by the last mic_record_vad (for diagnosing 'no prompt heard')
// Throw away buffered audio (call after playback so we don't hear ourselves).
void mic_flush(uint32_t ms = 300);
// Runtime tuning (serial: 'gain <x>', 'vad <n>'). Start values come from MIC_GAIN / VAD_THRESHOLD in app_config.h.
void mic_set_gain(float g);
float mic_gain();
void mic_set_threshold(int pp);
int mic_threshold();
int32_t peak_to_peak(const int16_t *s, size_t n);
