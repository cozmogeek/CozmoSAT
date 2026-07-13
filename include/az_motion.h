#pragma once

// Pure helpers for signed azimuth window (−270…+270, 0 = north). No Arduino deps.

float azClampUser(float az, float minAz = -270.0f, float maxAz = 270.0f);

// Error for absolute moves inside the window: target − current (no wrap).
float azErrorInWindow(float target, float current);

// True if moving linearly from → to crosses (or lands on) user az 0°.
bool azCrossesZero(float fromAz, float toAz);

float elClampUser(float el, float minEl = 0.0f, float maxEl = 90.0f);
