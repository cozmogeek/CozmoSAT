#pragma once

#include <Arduino.h>
#include <cstdarg>
#include <cstddef>
#include <cstdint>

namespace logbuf {

// Initialize internal buffer. Safe to call multiple times.
void init();

// Append a string (no formatting). Adds exactly the provided bytes.
void append(const char* s, size_t len);

// printf-style append + also prints to Serial.
void printf(const char* fmt, ...);

// println-style append + also prints to Serial.
void println(const char* s);

// Copy bytes from the ring buffer since `cursor` into `out`.
// Returns number of bytes written. Sets outNextCursor to the new cursor.
size_t readSince(uint32_t cursor, char* out, size_t outCap, uint32_t& outNextCursor);

}  // namespace logbuf

