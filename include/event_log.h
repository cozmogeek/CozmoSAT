#pragma once

#include <cstddef>
#include <cstdint>

namespace events {

// Load NVS history and bump boot counter. Call once at startup.
void begin();

// Start SNTP after WiFi is up (non-blocking). Safe to call more than once.
void startNtp();

// If NTP has just become valid, log a one-shot sync event. Call from the main loop.
void pollNtpSync();

// True once wall-clock time looks sane (post-NTP).
bool timeSynced();

// Append a notable event (INFO/WARN/ERROR/FATAL). Persists to NVS with a size cap.
void add(const char* level, const char* msg);
void addf(const char* level, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

void clear();

// Copy current event text (oldest→newest) into out. Returns bytes written (no NUL required in count).
size_t copyText(char* out, size_t outCap);

uint32_t bootCount();
uint32_t count();  // number of newline-terminated events currently stored

}  // namespace events
