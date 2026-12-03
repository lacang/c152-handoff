#pragma once
// Device event log: every diagnostic line is (1) printed to USB serial exactly as
// before and (2) kept in a small ring buffer that the Bridge client uploads as
// "device.log" over the existing WSS channel. After a reconnect the buffered
// lines are flushed, so the server timeline has the device side without USB.
//
// Never pass credentials, tokens, transcripts or audio content to these calls.
#include <Arduino.h>
#include <cstddef>
#include <cstdint>

constexpr size_t kDevLogLineBytes = 128;

struct DevLogEntry {
  uint32_t t_ms;   // device uptime when the event happened
  uint32_t seq;    // monotonically increasing, survives ring overwrites
  char line[kDevLogLineBytes];
};

void devlog_begin();                                   // call once after Serial.begin
void devlog_printf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void devlog_line(const char* line);                    // literal line
const char* devlog_boot_id();                          // 8 hex chars, new each boot
uint32_t devlog_pending();                             // entries waiting for upload
uint32_t devlog_dropped_take();                        // overwritten-before-upload count (resets)
// Copy up to `max` oldest pending entries into `out`; returns the count. Entries are
// removed only by devlog_commit(n) so a failed send can be retried.
size_t devlog_peek(DevLogEntry* out, size_t max);
void devlog_commit(size_t n);

#define DEVLOG(...) devlog_printf(__VA_ARGS__)
