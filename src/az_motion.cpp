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
