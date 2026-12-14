#pragma once
#include <Arduino.h>

// Parsed server JSON reply (any field may be empty).
struct ServerReply {
  int http = 0;          // HTTP status, <=0 on connection failure
  bool wake = false;     // /api/wake_check
  String led_state;      // "listening" | "speaking" | "panicked" | "alt_chime" | ...
  String audio_url;      // reply WAV
  String chime_url;      // wake chime WAV
  String reply_text;
  String interrupt_url;  // second-voice interruption WAV (empty = none)
  String interrupt_text;
  uint32_t interrupt_cut_ms = 0;  // cut the main reply off after this much audio
  String voice;          // optional "main"/"alt" if the server ever sends it
  bool ok() const { return http == 200; }
};

bool net_connect(uint32_t timeout_ms);
bool net_up();
void net_keepalive();                                                  // reconnect if dropped
bool net_status(ServerReply &r);                                       // GET /api/status
bool net_wake_check(const int16_t *pcm, size_t samples, ServerReply &r);
bool net_stream_audio(const int16_t *pcm, size_t samples, const String &voice, ServerReply &r);
bool net_ask(const String &prompt, ServerReply &r, const String &voice = "");                   // POST /api/ask
bool net_chime(ServerReply &r);                                        // GET /api/chime
bool net_telemetry();                                                  // POST /api/telemetry
bool reply_is_alt(const ServerReply &r);                            // pick amber vs blue
