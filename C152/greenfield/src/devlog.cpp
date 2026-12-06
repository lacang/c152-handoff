#include "devlog.h"

#include <esp_heap_caps.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace {
constexpr size_t kRing = 64;
// The ring lives in PSRAM so it costs no internal RAM (internal RAM is tight:
// TLS + I2S DMA + AEC; see the -0x7F00 mbedtls_ssl_setup failure in the logs).
DevLogEntry* ring = nullptr;
size_t head = 0;       // next write slot
size_t count = 0;      // pending entries
uint32_t next_seq = 1;
uint32_t dropped = 0;
char boot_id[9] = "";
portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

void push(const char* line) {
  if (ring == nullptr) return;
  portENTER_CRITICAL(&mux);
  if (count == kRing) {  // overwrite the oldest, remember that we lost it
    ++dropped;
    --count;
  }
  DevLogEntry& e = ring[head];
  e.t_ms = millis();
  e.seq = next_seq++;
  strlcpy(e.line, line, sizeof(e.line));
  head = (head + 1) % kRing;
  ++count;
  portEXIT_CRITICAL(&mux);
}
}  // namespace

void devlog_begin() {
  if (ring == nullptr) {
    ring = static_cast<DevLogEntry*>(heap_caps_calloc(kRing, sizeof(DevLogEntry), MALLOC_CAP_SPIRAM));
  }
  snprintf(boot_id, sizeof(boot_id), "%08lx", static_cast<unsigned long>(esp_random()));
}

const char* devlog_boot_id() { return boot_id; }

void devlog_line(const char* line) {
  if (line == nullptr) return;
  // Native USB CDC writes can wait seconds when no serial monitor has opened
  // the port or its TX buffer is full. The ring is the authoritative log path;
  // mirror to USB only when a reader is connected and the whole line fits.
  const size_t serial_bytes = strlen(line) + 2;
  if (Serial && Serial.availableForWrite() >= static_cast<int>(serial_bytes)) {
    Serial.println(line);
  }
  push(line);
}

void devlog_printf(const char* fmt, ...) {
  char buffer[kDevLogLineBytes];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buffer, sizeof(buffer), fmt, args);
  va_end(args);
  // Strip the trailing newline callers used with Serial.printf.
  size_t n = strlen(buffer);
  while (n > 0 && (buffer[n - 1] == '\n' || buffer[n - 1] == '\r')) buffer[--n] = '\0';
  devlog_line(buffer);
}

uint32_t devlog_pending() {
  portENTER_CRITICAL(&mux);
  const uint32_t n = count;
  portEXIT_CRITICAL(&mux);
  return n;
}

uint32_t devlog_dropped_take() {
  portENTER_CRITICAL(&mux);
  const uint32_t n = dropped;
  dropped = 0;
  portEXIT_CRITICAL(&mux);
  return n;
}

size_t devlog_peek(DevLogEntry* out, size_t max) {
  if (ring == nullptr) return 0;
  portENTER_CRITICAL(&mux);
  const size_t n = count < max ? count : max;
  const size_t start = (head + kRing - count) % kRing;
  for (size_t i = 0; i < n; ++i) out[i] = ring[(start + i) % kRing];
  portEXIT_CRITICAL(&mux);
  return n;
}

void devlog_commit(size_t n) {
  portENTER_CRITICAL(&mux);
  count = n > count ? 0 : count - n;
  portEXIT_CRITICAL(&mux);
}
