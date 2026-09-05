#include "event_log.h"

#include <Arduino.h>
#include <Preferences.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <time.h>

#include "config.h"
#include "log_buffer.h"

namespace events {

// Keep well under Preferences/NVS practical string limits.
static constexpr size_t kMaxBytes = 2048;
static constexpr size_t kMaxLine = 180;
static constexpr const char kNs[] = "rotevt";
// Anything before this is treated as "not synced yet" (2023-11-14 UTC).
static constexpr time_t kMinValidEpoch = 1700000000;

static char g_text[kMaxBytes + 1];
static size_t g_len = 0;
static uint32_t g_seq = 0;
static uint32_t g_boot = 0;
static uint32_t g_count = 0;
static bool g_ntp_started = false;
static bool g_ntp_sync_logged = false;
static portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;

static void recountUnlocked() {
  uint32_t n = 0;
  for (size_t i = 0; i < g_len; i++) {
    if (g_text[i] == '\n') n++;
  }
  g_count = n;
}

static void persistSnapshot(const char* text, uint32_t seq) {
  Preferences prefs;
  if (!prefs.begin(kNs, false)) return;
  prefs.putString("log", text);
  prefs.putUInt("seq", seq);
  prefs.end();
  delay(1);
}

static void trimFrontUnlocked(size_t need) {
  while (g_len + need > kMaxBytes && g_len > 0) {
    const char* nl = static_cast<const char*>(memchr(g_text, '\n', g_len));
    if (!nl) {
      g_len = 0;
      g_text[0] = 0;
      break;
    }
    const size_t drop = static_cast<size_t>(nl - g_text) + 1;
    memmove(g_text, g_text + drop, g_len - drop);
    g_len -= drop;
    g_text[g_len] = 0;
  }
  recountUnlocked();
}

static bool wallClock(struct tm* out) {
  if (!out) return false;
  // TZ is only applied in startNtp(). Before that, localtime_r treats the RTC
  // epoch as UTC and can print "tomorrow morning" for evening Pacific time.
  if (!g_ntp_started) return false;
  const time_t now = time(nullptr);
  if (now < kMinValidEpoch) return false;
  return localtime_r(&now, out) != nullptr;
}

bool timeSynced() {
  return g_ntp_started && time(nullptr) >= kMinValidEpoch;
}

void begin() {
  Preferences prefs;
  String stored;
  uint32_t boot = 0;
  uint32_t seq = 0;
  if (prefs.begin(kNs, true)) {
    stored = prefs.getString("log", "");
    boot = prefs.getUInt("boot", 0);
    seq = prefs.getUInt("seq", 0);
    prefs.end();
  }

  g_boot = boot + 1;
  g_seq = seq;
  g_len = 0;
  g_text[0] = 0;
  if (stored.length() > 0) {
    const size_t n =
        stored.length() < kMaxBytes ? static_cast<size_t>(stored.length()) : kMaxBytes;
    memcpy(g_text, stored.c_str(), n);
    g_len = n;
    g_text[g_len] = 0;
  }
  recountUnlocked();

  if (prefs.begin(kNs, false)) {
    prefs.putUInt("boot", g_boot);
    prefs.end();
  }
}

void startNtp() {
  if (g_ntp_started) return;
  g_ntp_started = true;
  g_ntp_sync_logged = false;
  configTzTime(NTP_TZ, NTP_SERVER1, NTP_SERVER2);
  logbuf::printf("NTP starting tz=%s servers=%s,%s\n", NTP_TZ, NTP_SERVER1, NTP_SERVER2);
}

void pollNtpSync() {
  if (!g_ntp_started || g_ntp_sync_logged) return;
  struct tm tm{};
  if (!wallClock(&tm)) return;
  g_ntp_sync_logged = true;
  char when[32];
  strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &tm);
  addf("INFO", "NTP synced local=%s", when);
}

void add(const char* level, const char* msg) {
  if (!level) level = "INFO";
  if (!msg) msg = "";

  char line[kMaxLine + 8];
  char snapshot[kMaxBytes + 1];
  uint32_t seq_snap = 0;
  size_t line_len = 0;

  portENTER_CRITICAL(&g_mux);
  g_seq++;
  const uint32_t seq = g_seq;
  const uint32_t boot = g_boot;
  portEXIT_CRITICAL(&g_mux);

  const uint32_t ms = millis();
  struct tm tm{};
  int n = 0;
  if (wallClock(&tm)) {
    char stamp[24];
    strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", &tm);
    n = snprintf(line, sizeof(line), "#%lu %s %s %s\n", static_cast<unsigned long>(seq), stamp, level,
                 msg);
  } else {
    n = snprintf(line, sizeof(line), "#%lu boot%lu +%lu.%03lus %s %s\n",
                 static_cast<unsigned long>(seq), static_cast<unsigned long>(boot),
                 static_cast<unsigned long>(ms / 1000UL), static_cast<unsigned long>(ms % 1000UL),
                 level, msg);
  }
  if (n <= 0) return;
  line_len = static_cast<size_t>(n);
  if (line_len >= sizeof(line)) {
    line[sizeof(line) - 2] = '\n';
    line[sizeof(line) - 1] = 0;
    line_len = sizeof(line) - 1;
  }

  portENTER_CRITICAL(&g_mux);
  trimFrontUnlocked(line_len);
  if (line_len > kMaxBytes) line_len = kMaxBytes;
  memcpy(g_text + g_len, line, line_len);
  g_len += line_len;
  g_text[g_len] = 0;
  if (line_len > 0 && line[line_len - 1] == '\n') g_count++;
  memcpy(snapshot, g_text, g_len + 1);
  seq_snap = g_seq;
  portEXIT_CRITICAL(&g_mux);

  persistSnapshot(snapshot, seq_snap);

  // Mirror into the debug ring + Serial.
  logbuf::append(line, line_len);
  Serial.write(reinterpret_cast<const uint8_t*>(line), line_len);
}

void addf(const char* level, const char* fmt, ...) {
  char msg[128];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  add(level, msg);
}

void clear() {
  portENTER_CRITICAL(&g_mux);
  g_len = 0;
  g_count = 0;
  g_text[0] = 0;
  const uint32_t seq_snap = g_seq;
  portEXIT_CRITICAL(&g_mux);
  persistSnapshot("", seq_snap);
  logbuf::println("events: cleared");
}

size_t copyText(char* out, size_t outCap) {
  if (!out || outCap == 0) return 0;
  portENTER_CRITICAL(&g_mux);
  size_t n = g_len;
  if (n >= outCap) n = outCap - 1;
  memcpy(out, g_text, n);
  out[n] = 0;
  portEXIT_CRITICAL(&g_mux);
  return n;
}

uint32_t bootCount() { return g_boot; }
uint32_t count() { return g_count; }

}  // namespace events
