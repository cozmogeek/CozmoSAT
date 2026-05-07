#include "log_buffer.h"

#include <cstdio>
#include <cstring>

namespace logbuf {

static constexpr size_t kCap = 8192;
static char g_buf[kCap];
static uint32_t g_write = 0;  // monotonically increasing cursor
static portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;

static constexpr uint32_t kDupReportPeriodMs = 15000;
static char g_last_line[256];
static size_t g_last_line_len = 0;
static uint32_t g_dup_count = 0;
static uint32_t g_last_dup_report_ms = 0;

void init() {
  // Nothing to do; statics are zeroed.
}

static void appendNoLock(const char* s, size_t len) {
  for (size_t i = 0; i < len; i++) {
    g_buf[g_write % kCap] = s[i];
    g_write++;
  }
}

void append(const char* s, size_t len) {
  if (!s || len == 0) return;
  taskENTER_CRITICAL(&g_mux);
  appendNoLock(s, len);
  taskEXIT_CRITICAL(&g_mux);
}

static void emitNoLock(const char* s, size_t len) {
  // Serial output is not protected by our mux; keep writes small.
  Serial.write(reinterpret_cast<const uint8_t*>(s), len);
  appendNoLock(s, len);
}

static void emitDupSummaryIfNeededNoLock(bool force) {
  if (g_dup_count == 0) return;
  const uint32_t now = millis();
  if (!force && (now - g_last_dup_report_ms) < kDupReportPeriodMs) return;

  char msg[128];
  int n = snprintf(msg, sizeof(msg), "[log] (previous line repeated %lu times)\n",
                   static_cast<unsigned long>(g_dup_count));
  if (n > 0) {
    emitNoLock(msg, static_cast<size_t>(n));
  }
  g_dup_count = 0;
  g_last_dup_report_ms = now;
}

static void emitLineFiltered(const char* line, size_t len) {
  // Only filter complete lines ending with '\n'.
  if (!line || len == 0 || line[len - 1] != '\n') return;

  taskENTER_CRITICAL(&g_mux);

  if (g_last_line_len == len && memcmp(g_last_line, line, len) == 0) {
    g_dup_count++;
    emitDupSummaryIfNeededNoLock(false);
    taskEXIT_CRITICAL(&g_mux);
    return;
  }

  // Line changed: emit summary for previous repeats, then the new line.
  emitDupSummaryIfNeededNoLock(true);
  emitNoLock(line, len);

  // Track last line (bounded).
  g_last_line_len = (len > sizeof(g_last_line)) ? sizeof(g_last_line) : len;
  memcpy(g_last_line, line, g_last_line_len);
  g_last_dup_report_ms = millis();

  taskEXIT_CRITICAL(&g_mux);
}

void printf(const char* fmt, ...) {
  if (!fmt) return;
  char tmp[256];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
  va_end(ap);
  if (n < 0) return;
  if (n >= static_cast<int>(sizeof(tmp))) n = static_cast<int>(sizeof(tmp)) - 1;

  // Filter only complete single-line messages ending with '\n'.
  if (n > 0 && tmp[n - 1] == '\n' && memchr(tmp, '\n', static_cast<size_t>(n) - 1) == nullptr) {
    emitLineFiltered(tmp, static_cast<size_t>(n));
    return;
  }

  // For non-line / multi-line messages, just pass through.
  Serial.write(reinterpret_cast<const uint8_t*>(tmp), static_cast<size_t>(n));
  append(tmp, static_cast<size_t>(n));
}

void println(const char* s) {
  if (!s) s = "";
  char tmp[256];
  int n = snprintf(tmp, sizeof(tmp), "%s\n", s);
  if (n <= 0) return;
  if (n >= static_cast<int>(sizeof(tmp))) n = static_cast<int>(sizeof(tmp)) - 1;
  emitLineFiltered(tmp, static_cast<size_t>(n));
}

size_t readSince(uint32_t cursor, char* out, size_t outCap, uint32_t& outNextCursor) {
  if (!out || outCap == 0) {
    outNextCursor = cursor;
    return 0;
  }

  taskENTER_CRITICAL(&g_mux);
  const uint32_t write = g_write;
  // If cursor is too old (overwritten), clamp to oldest still available.
  const uint32_t oldest = (write > kCap) ? (write - static_cast<uint32_t>(kCap)) : 0u;
  uint32_t c = cursor;
  if (c < oldest) c = oldest;
  if (c > write) c = write;

  size_t n = 0;
  while (c < write && n < outCap) {
    out[n++] = g_buf[c % kCap];
    c++;
  }
  outNextCursor = c;
  taskEXIT_CRITICAL(&g_mux);
  return n;
}

}  // namespace logbuf

