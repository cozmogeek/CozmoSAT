#include "az_motion.h"

#include <cmath>

float azClampUser(float az, float minAz, float maxAz) {
  if (az < minAz) return minAz;
  if (az > maxAz) return maxAz;
  return az;
}

float azErrorInWindow(float target, float current) {
  return target - current;
}

bool azCrossesZero(float fromAz, float toAz) {
  if (fromAz == 0.0f || toAz == 0.0f) return true;
  if ((fromAz < 0.0f && toAz > 0.0f) || (fromAz > 0.0f && toAz < 0.0f)) return true;
  return false;
}

float elClampUser(float el, float minEl, float maxEl) {
  if (el < minEl) return minEl;
  if (el > maxEl) return maxEl;
  return el;
}

float azFoldToUserWindow(float az, float minAz, float maxAz) {
  // Travel window is 540° wide; one ±360 fold is enough for modest overshoot.
  while (az > maxAz) az -= 360.0f;
  while (az < minAz) az += 360.0f;
  return az;
}

bool azAtOrPastMin(float az, float minAz) { return az <= minAz; }
bool azAtOrPastMax(float az, float maxAz) { return az >= maxAz; }

float azClipRelative(float current, float delta, float minAz, float maxAz) {
  if (delta < 0.0f && current <= minAz) return 0.0f;
  if (delta > 0.0f && current >= maxAz) return 0.0f;
  const float dest = current + delta;
  if (dest < minAz) return minAz - current;
  if (dest > maxAz) return maxAz - current;
  return delta;
}
