/**
 * ESP32: Hamlib rotctld-compatible TCP -> RS485 Pelco-D pan/tilt.
 * Compatible with `rotctl -m 2 -r host[:4533]` (NET rotctl) and rotctld clients.
 *
 * Default protocol (see Hamlib rotctl_parse / rotctld.1): get commands return
 * values without RPRT on success; other commands end with "RPRT x\n".
 */
// NOTE: This file is the single source of truth (PlatformIO-only project).

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <cctype>
#include <cmath>
#include <cstring>

#include "config.h"
#include "log_buffer.h"
#include "rotator_app.h"
#include "web_ui.h"

// Hamlib RIG_E* (wire format is negative of these small integers)
static constexpr int kRigOk = 0;
static constexpr int kRigEinval = -1;   // RIG_EINVAL
static constexpr int kRigEnimpl = -4;   // RIG_ENIMPL
static constexpr int kRigEnavail = -11; // RIG_ENAVAIL

// Hamlib ROT_MOVE_* (rotator.h)
static constexpr int kMoveUp = 1 << 1;
static constexpr int kMoveDown = 1 << 2;
static constexpr int kMoveLeft = 1 << 3;
static constexpr int kMoveRight = 1 << 4;
static constexpr int kMoveUpLeft = 1 << 5;
static constexpr int kMoveUpRight = 1 << 6;
static constexpr int kMoveDownLeft = 1 << 7;
static constexpr int kMoveDownRight = 1 << 8;

static constexpr uint8_t kPelcoPanLeft = 0x04;
static constexpr uint8_t kPelcoPanRight = 0x02;
static constexpr uint8_t kPelcoTiltUp = 0x08;
static constexpr uint8_t kPelcoTiltDown = 0x10;

static HardwareSerial Rs485(kRsSerialPortNum);
static SemaphoreHandle_t g_rs485_mutex = nullptr;

static float g_az = 0.0f;
static float g_el = 0.0f;
static float g_target_az = 0.0f;
static float g_target_el = 0.0f;
static bool g_has_target = false;
static bool g_stopped = true;
static volatile bool g_estop = false;

// Jog: Hamlib M command (0 = not jogging). Speed -1 means "no change" (Hamlib).
static int g_move_dir = 0;
static int g_move_speed = 50;
static int g_last_move_speed = 50;

static portMUX_TYPE g_el_cfg_mux = portMUX_INITIALIZER_UNLOCKED;
static float g_cfg_elevation_scale = kElevationUserScaleDefault;
static float g_cfg_elevation_offset_deg = kElevationUserOffsetDegDefault;
static float g_cfg_elevation_min_deg = kElevationMinDegDefault;
static float g_cfg_elevation_max_deg = kElevationMaxDegDefault;
static bool g_cfg_pelco_tilt_cmd_invert = false;
static float g_cfg_park_az_deg = kParkAzimuth;
static float g_cfg_park_el_deg = kParkElevation;
static bool g_cfg_az_endstops = kAzimuthEndstopsDefault;
static float g_cfg_az_min_deg = kAzimuthMinDegDefault;
static float g_cfg_az_max_deg = kAzimuthMaxDegDefault;
static float g_cfg_az_offset_deg = 0.0f;
static bool g_cfg_az_pan_invert_180 = kAzimuthPanInvert180Default;
static int g_cfg_track_max_pan = kMaxPanTiltSpeed;
static int g_cfg_track_max_tilt = kMaxPanTiltSpeed;
static float g_cfg_track_kp_pan = 2.0f;
static float g_cfg_track_kp_tilt = 2.0f;
static int g_cfg_track_min_pan = 6;
static int g_cfg_track_min_tilt = 6;
static uint32_t g_cfg_failsafe_no_progress_ms = 4000;

static constexpr const char kPrefNamespace[] = "rotcfg";

static bool azEndstopsEnabled() {
  bool v = kAzimuthEndstopsDefault;
  portENTER_CRITICAL(&g_el_cfg_mux);
  v = g_cfg_az_endstops;
  portEXIT_CRITICAL(&g_el_cfg_mux);
  return v;
}

static void azGetWindow(float& outMin, float& outMax) {
  outMin = kAzimuthMinDegDefault;
  outMax = kAzimuthMaxDegDefault;
  portENTER_CRITICAL(&g_el_cfg_mux);
  outMin = g_cfg_az_min_deg;
  outMax = g_cfg_az_max_deg;
  portEXIT_CRITICAL(&g_el_cfg_mux);
}

static void trackGetTuning(int& outMaxPan, int& outMaxTilt, float& outKpPan, float& outKpTilt,
                           int& outMinPan, int& outMinTilt) {
  outMaxPan = kMaxPanTiltSpeed;
  outMaxTilt = kMaxPanTiltSpeed;
  outKpPan = 2.0f;
  outKpTilt = 2.0f;
  outMinPan = 1;
  outMinTilt = 1;
  portENTER_CRITICAL(&g_el_cfg_mux);
  outMaxPan = g_cfg_track_max_pan;
  outMaxTilt = g_cfg_track_max_tilt;
  outKpPan = g_cfg_track_kp_pan;
  outKpTilt = g_cfg_track_kp_tilt;
  outMinPan = g_cfg_track_min_pan;
  outMinTilt = g_cfg_track_min_tilt;
  portEXIT_CRITICAL(&g_el_cfg_mux);
  if (outMinPan < 1) outMinPan = 1;
  if (outMinPan > 63) outMinPan = 63;
  if (outMinTilt < 1) outMinTilt = 1;
  if (outMinTilt > 63) outMinTilt = 63;
  if (outMaxPan < 1) outMaxPan = 1;
  if (outMaxPan > 63) outMaxPan = 63;
  if (outMaxTilt < 1) outMaxTilt = 1;
  if (outMaxTilt > 63) outMaxTilt = 63;
  if (outMaxPan < outMinPan) outMaxPan = outMinPan;
  if (outMaxTilt < outMinTilt) outMaxTilt = outMinTilt;
  if (outKpPan < 0.1f) outKpPan = 0.1f;
  if (outKpPan > 50.0f) outKpPan = 50.0f;
  if (outKpTilt < 0.1f) outKpTilt = 0.1f;
  if (outKpTilt > 50.0f) outKpTilt = 50.0f;
}

static float azGetOffsetDeg() {
  float v = 0.0f;
  portENTER_CRITICAL(&g_el_cfg_mux);
  v = g_cfg_az_offset_deg;
  portEXIT_CRITICAL(&g_el_cfg_mux);
  return v;
}

static bool azPanInvert180() {
  bool v = kAzimuthPanInvert180Default;
  portENTER_CRITICAL(&g_el_cfg_mux);
  v = g_cfg_az_pan_invert_180;
  portEXIT_CRITICAL(&g_el_cfg_mux);
  return v;
}

static uint32_t failsafeNoProgressMs() {
  uint32_t v = 4000;
  portENTER_CRITICAL(&g_el_cfg_mux);
  v = g_cfg_failsafe_no_progress_ms;
  portEXIT_CRITICAL(&g_el_cfg_mux);
  if (v < 500) v = 500;
  if (v > 30000) v = 30000;
  return v;
}

static float normalizeAz0To360(float az) {
  az = fmodf(az + 3600.0f, 360.0f);
  if (az < 0.0f) az += 360.0f;
  if (az >= 360.0f) az -= 360.0f;
  return az;
}

// Pelco pan degrees -> internal raw az stored in g_az (before az_offset).
static float pelcoPanToInternalAz(float panDeg) {
  float a = normalizeAz0To360(panDeg);
  if (azPanInvert180()) return normalizeAz0To360(a + 180.0f);
  return a;
}

static float rawAzToUserAz(float rawAz) { return normalizeAz0To360(rawAz + azGetOffsetDeg()); }
static float userAzToRawAz(float userAz) { return normalizeAz0To360(userAz - azGetOffsetDeg()); }

static float clampAzToWindow(float az) {
  // az is RAW azimuth (0..360). The configured window is in USER azimuth degrees.
  az = normalizeAz0To360(az);
  if (!azEndstopsEnabled()) return az;
  float lo, hi;
  azGetWindow(lo, hi);
  if (!(hi > lo)) return az;
  const float loRaw = userAzToRawAz(lo);
  const float hiRaw = userAzToRawAz(hi);
  // Treat the raw window as a contiguous unwrapped segment starting at loRaw.
  float hiUnwrapped = hiRaw;
  if (hiUnwrapped <= loRaw) hiUnwrapped += 360.0f;
  float a = az;
  if (a < loRaw) a += 360.0f;
  if (a < loRaw) a = loRaw;
  if (a > hiUnwrapped) a = hiUnwrapped;
  return normalizeAz0To360(a);
}

static float deviceElToUserEl(float elDevice) {
  float scale = 1.0f;
  float off = 0.0f;
  portENTER_CRITICAL(&g_el_cfg_mux);
  scale = g_cfg_elevation_scale;
  off = g_cfg_elevation_offset_deg;
  portEXIT_CRITICAL(&g_el_cfg_mux);
  return scale * elDevice + off;
}

// Inverse of deviceElToUserEl when |scale|==1: el_device = scale * (el_user - offset).
static float userElToDeviceEl(float elUser) {
  float scale = 1.0f;
  float off = 0.0f;
  portENTER_CRITICAL(&g_el_cfg_mux);
  scale = g_cfg_elevation_scale;
  off = g_cfg_elevation_offset_deg;
  portEXIT_CRITICAL(&g_el_cfg_mux);
  return scale * (elUser - off);
}

static float clampUserEl(float el) {
  float lo = kElevationMinDegDefault;
  float hi = kElevationMaxDegDefault;
  portENTER_CRITICAL(&g_el_cfg_mux);
  lo = g_cfg_elevation_min_deg;
  hi = g_cfg_elevation_max_deg;
  portEXIT_CRITICAL(&g_el_cfg_mux);
  if (el < lo) return lo;
  if (el > hi) return hi;
  return el;
}

// --- Hamlib rotctl wire (0..90°) <-> user antenna elevation [el_min, el_max] ---
static float userElToRotctlEl(float elUser) {
  float lo = kElevationMinDegDefault;
  float hi = kElevationMaxDegDefault;
  portENTER_CRITICAL(&g_el_cfg_mux);
  lo = g_cfg_elevation_min_deg;
  hi = g_cfg_elevation_max_deg;
  portEXIT_CRITICAL(&g_el_cfg_mux);
  const float rLo = kRotctlHamlibElMinDeg;
  const float rHi = kRotctlHamlibElMaxDeg;
  if (!(hi > lo)) return rLo;
  float t = (elUser - lo) / (hi - lo);
  if (t < 0.0f) t = 0.0f;
  if (t > 1.0f) t = 1.0f;
  return rLo + t * (rHi - rLo);
}

static float rotctlElToUserEl(float elRotctl) {
  float lo = kElevationMinDegDefault;
  float hi = kElevationMaxDegDefault;
  portENTER_CRITICAL(&g_el_cfg_mux);
  lo = g_cfg_elevation_min_deg;
  hi = g_cfg_elevation_max_deg;
  portEXIT_CRITICAL(&g_el_cfg_mux);
  const float rLo = kRotctlHamlibElMinDeg;
  const float rHi = kRotctlHamlibElMaxDeg;
  if (!(hi > lo)) return clampUserEl(lo);
  float e = elRotctl;
  if (e < rLo) e = rLo;
  if (e > rHi) e = rHi;
  const float t = (e - rLo) / (rHi - rLo);
  return clampUserEl(lo + t * (hi - lo));
}

static bool pelcoTiltCmdInvert() {
  bool v = false;
  portENTER_CRITICAL(&g_el_cfg_mux);
  v = g_cfg_pelco_tilt_cmd_invert;
  portEXIT_CRITICAL(&g_el_cfg_mux);
  return v;
}

// Pelco "tilt up" command increases signed device elevation before user scale/offset.
static bool pelcoTiltUpIncreasesDeviceEl() {
  return !kPelcoTiltPositionPositiveIsDown;
}

// Pick tilt up/down so reported user elevation moves toward reducing errEl.
static void pelcoApplyTiltCmdForUserElError(uint8_t& cmd2, float errEl) {
  if (fabsf(errEl) < 1e-6f) return;
  float scale = 1.0f;
  portENTER_CRITICAL(&g_el_cfg_mux);
  scale = g_cfg_elevation_scale;
  portEXIT_CRITICAL(&g_el_cfg_mux);
  const bool wantMoreUser = errEl > 0.0f;
  const bool wantMoreDevice = (scale >= 0.0f) ? wantMoreUser : !wantMoreUser;
  const bool useUp = (wantMoreDevice == pelcoTiltUpIncreasesDeviceEl());
  cmd2 |= useUp ? kPelcoTiltUp : kPelcoTiltDown;
}

// Swap Pelco tilt up/down bits (mount/wiring vs driver convention).
static void pelcoMaybeSwapTiltCmd(uint8_t& cmd2) {
  if (!pelcoTiltCmdInvert()) return;
  if (cmd2 & kPelcoTiltUp) {
    cmd2 = static_cast<uint8_t>(cmd2 & static_cast<uint8_t>(~kPelcoTiltUp));
    cmd2 = static_cast<uint8_t>(cmd2 | kPelcoTiltDown);
  } else if (cmd2 & kPelcoTiltDown) {
    cmd2 = static_cast<uint8_t>(cmd2 & static_cast<uint8_t>(~kPelcoTiltDown));
    cmd2 = static_cast<uint8_t>(cmd2 | kPelcoTiltUp);
  }
}

static void persistElCfgToPrefs();

static void loadElCfgFromPrefs() {
  Preferences prefs;
  if (!prefs.begin(kPrefNamespace, true)) {
    logbuf::println("rotcfg: NVS open failed, using elevation defaults");
    return;
  }
  g_cfg_elevation_scale = prefs.getFloat("el_scale", kElevationUserScaleDefault);
  g_cfg_elevation_offset_deg = prefs.getFloat("el_off", kElevationUserOffsetDegDefault);
  g_cfg_elevation_min_deg = prefs.getFloat("el_min", kElevationMinDegDefault);
  g_cfg_elevation_max_deg = prefs.getFloat("el_max", kElevationMaxDegDefault);

  if (fabsf(fabsf(g_cfg_elevation_scale) - 1.0f) > 0.05f) {
    g_cfg_elevation_scale = kElevationUserScaleDefault;
  } else {
    g_cfg_elevation_scale = (g_cfg_elevation_scale >= 0.0f) ? 1.0f : -1.0f;
  }
  if (g_cfg_elevation_min_deg >= g_cfg_elevation_max_deg) {
    g_cfg_elevation_min_deg = kElevationMinDegDefault;
    g_cfg_elevation_max_deg = kElevationMaxDegDefault;
  }
  bool migrated_el = false;
  if (g_cfg_elevation_min_deg < 0.0f) {
    logbuf::println("rotcfg: migrating el_min/max to 0..90 dial");
    g_cfg_elevation_min_deg = kElevationMinDegDefault;
    g_cfg_elevation_max_deg = kElevationMaxDegDefault;
    migrated_el = true;
    if (fabsf(g_cfg_elevation_offset_deg) < 0.01f && g_cfg_elevation_scale < 0.0f) {
      g_cfg_elevation_offset_deg = kElevationUserOffsetDegDefault;
    }
  }
  g_cfg_pelco_tilt_cmd_invert = prefs.getBool("tilt_inv", false);
  g_cfg_park_az_deg = prefs.getFloat("park_az", kParkAzimuth);
  g_cfg_park_el_deg = prefs.getFloat("park_el", kParkElevation);
  g_cfg_az_endstops = prefs.getBool("az_endstops", kAzimuthEndstopsDefault);
  g_cfg_az_min_deg = prefs.getFloat("az_min", kAzimuthMinDegDefault);
  g_cfg_az_max_deg = prefs.getFloat("az_max", kAzimuthMaxDegDefault);
  g_cfg_az_offset_deg = prefs.getFloat("az_off", 0.0f);
  g_cfg_az_pan_invert_180 = prefs.getBool("pan_inv180", kAzimuthPanInvert180Default);
  g_cfg_track_max_pan = prefs.getInt("trk_max_p", kMaxPanTiltSpeed);
  g_cfg_track_max_tilt = prefs.getInt("trk_max_t", kMaxPanTiltSpeed);
  g_cfg_track_kp_pan = prefs.getFloat("trk_kp_p", 2.0f);
  g_cfg_track_kp_tilt = prefs.getFloat("trk_kp_t", 2.0f);
  g_cfg_track_min_pan = prefs.getInt("trk_min_p", 6);
  g_cfg_track_min_tilt = prefs.getInt("trk_min_t", 6);
  g_cfg_failsafe_no_progress_ms = static_cast<uint32_t>(prefs.getUInt("fs_np_ms", 4000));
  prefs.end();

  if (g_cfg_az_min_deg < 0.0f || g_cfg_az_min_deg > 360.0f || g_cfg_az_max_deg < 0.0f ||
      g_cfg_az_max_deg > 360.0f || !(g_cfg_az_max_deg > g_cfg_az_min_deg)) {
    g_cfg_az_min_deg = kAzimuthMinDegDefault;
    g_cfg_az_max_deg = kAzimuthMaxDegDefault;
  }
  if (g_cfg_az_offset_deg < -360.0f || g_cfg_az_offset_deg > 360.0f) g_cfg_az_offset_deg = 0.0f;

  if (g_cfg_track_max_pan < 1 || g_cfg_track_max_pan > 63) g_cfg_track_max_pan = kMaxPanTiltSpeed;
  if (g_cfg_track_max_tilt < 1 || g_cfg_track_max_tilt > 63) g_cfg_track_max_tilt = kMaxPanTiltSpeed;
  if (g_cfg_track_kp_pan < 0.1f || g_cfg_track_kp_pan > 50.0f) g_cfg_track_kp_pan = 2.0f;
  if (g_cfg_track_kp_tilt < 0.1f || g_cfg_track_kp_tilt > 50.0f) g_cfg_track_kp_tilt = 2.0f;
  if (g_cfg_track_min_pan < 1 || g_cfg_track_min_pan > 63) g_cfg_track_min_pan = 6;
  if (g_cfg_track_min_tilt < 1 || g_cfg_track_min_tilt > 63) g_cfg_track_min_tilt = 6;
  if (g_cfg_track_max_pan < g_cfg_track_min_pan) g_cfg_track_max_pan = g_cfg_track_min_pan;
  if (g_cfg_track_max_tilt < g_cfg_track_min_tilt) g_cfg_track_max_tilt = g_cfg_track_min_tilt;
  if (g_cfg_failsafe_no_progress_ms < 500 || g_cfg_failsafe_no_progress_ms > 30000)
    g_cfg_failsafe_no_progress_ms = 4000;

  if (migrated_el) persistElCfgToPrefs();

  logbuf::printf(
      "rotcfg: el scale=%.0f offset=%.2f min=%.2f max=%.2f tilt_inv=%d park_az=%.2f park_el=%.2f az_endstops=%d az_min=%.2f az_max=%.2f trk_max_p=%d trk_max_t=%d trk_kp_p=%.2f trk_kp_t=%.2f trk_min_p=%d trk_min_t=%d\n",
      static_cast<double>(g_cfg_elevation_scale), static_cast<double>(g_cfg_elevation_offset_deg),
      static_cast<double>(g_cfg_elevation_min_deg), static_cast<double>(g_cfg_elevation_max_deg),
      g_cfg_pelco_tilt_cmd_invert ? 1 : 0, static_cast<double>(g_cfg_park_az_deg),
      static_cast<double>(g_cfg_park_el_deg), g_cfg_az_endstops ? 1 : 0,
      static_cast<double>(g_cfg_az_min_deg), static_cast<double>(g_cfg_az_max_deg),
      g_cfg_track_max_pan, g_cfg_track_max_tilt, static_cast<double>(g_cfg_track_kp_pan),
      static_cast<double>(g_cfg_track_kp_tilt), g_cfg_track_min_pan, g_cfg_track_min_tilt);
}

static void persistElCfgToPrefs() {
  Preferences prefs;
  if (!prefs.begin(kPrefNamespace, false)) {
    logbuf::println("rotcfg: NVS write open failed");
    return;
  }
  prefs.putFloat("el_scale", g_cfg_elevation_scale);
  prefs.putFloat("el_off", g_cfg_elevation_offset_deg);
  prefs.putFloat("el_min", g_cfg_elevation_min_deg);
  prefs.putFloat("el_max", g_cfg_elevation_max_deg);
  prefs.putBool("tilt_inv", g_cfg_pelco_tilt_cmd_invert);
  prefs.putFloat("park_az", g_cfg_park_az_deg);
  prefs.putFloat("park_el", g_cfg_park_el_deg);
  prefs.putBool("az_endstops", g_cfg_az_endstops);
  prefs.putFloat("az_min", g_cfg_az_min_deg);
  prefs.putFloat("az_max", g_cfg_az_max_deg);
  prefs.putFloat("az_off", g_cfg_az_offset_deg);
  prefs.putBool("pan_inv180", g_cfg_az_pan_invert_180);
  prefs.putInt("trk_max_p", g_cfg_track_max_pan);
  prefs.putInt("trk_max_t", g_cfg_track_max_tilt);
  prefs.putFloat("trk_kp_p", g_cfg_track_kp_pan);
  prefs.putFloat("trk_kp_t", g_cfg_track_kp_tilt);
  prefs.putInt("trk_min_p", g_cfg_track_min_pan);
  prefs.putInt("trk_min_t", g_cfg_track_min_tilt);
  prefs.putUInt("fs_np_ms", static_cast<unsigned>(g_cfg_failsafe_no_progress_ms));
  prefs.end();
}

static void clampLiveElStateToLimits() {
  g_el = clampUserEl(g_el);
  g_target_el = clampUserEl(g_target_el);
}

static void clampLiveAzStateToLimits() {
  g_az = clampAzToWindow(g_az);
  g_target_az = clampAzToWindow(g_target_az);
}

static bool jsonKeyPresent(const String& body, const char* key) {
  return body.indexOf(key) >= 0;
}

static float normalizeAzError(float target, float current) {
  float e = target - current;
  while (e > 180.0f) e -= 360.0f;
  while (e < -180.0f) e += 360.0f;
  return e;
}

static float chooseAzErrorWithEndstops(float targetAz, float currentAz) {
  // targetAz/currentAz are RAW 0..360. Window is configured in USER az degrees.
  if (!azEndstopsEnabled()) return normalizeAzError(targetAz, currentAz);

  float loUser = kAzimuthMinDegDefault;
  float hiUser = kAzimuthMaxDegDefault;
  azGetWindow(loUser, hiUser);
  if (!(hiUser > loUser)) return normalizeAzError(targetAz, currentAz);
  const float loRaw = userAzToRawAz(loUser);
  float hiRaw = userAzToRawAz(hiUser);
  if (hiRaw <= loRaw) hiRaw += 360.0f;

  float cur = normalizeAz0To360(currentAz);
  if (cur < loRaw) cur += 360.0f;
  float tgt = normalizeAz0To360(targetAz);
  if (tgt < loRaw) tgt += 360.0f;
  // Clamp to window before planning.
  if (cur < loRaw) cur = loRaw;
  if (cur > hiRaw) cur = hiRaw;
  if (tgt < loRaw) tgt = loRaw;
  if (tgt > hiRaw) tgt = hiRaw;

  // Consider equivalent targets (tgt, tgt+360, tgt-360) and pick the smallest move
  // that stays entirely inside [lo, hi].
  const float cand[3] = {tgt, tgt + 360.0f, tgt - 360.0f};
  bool found = false;
  float bestErr = 0.0f;
  float bestMag = 0.0f;
  for (float t : cand) {
    const float err = t - cur;
    const float end = cur + err;
    const float segMin = fminf(cur, end);
    const float segMax = fmaxf(cur, end);
    if (segMin < loRaw || segMax > hiRaw) continue;
    const float mag = fabsf(err);
    if (!found || mag < bestMag) {
      found = true;
      bestMag = mag;
      bestErr = err;
    }
  }

  if (!found) {
    // No valid wrap-free path; fall back to a simple direct (non-wrapped) delta within the window.
    return tgt - cur;
  }
  return bestErr;
}

static void rs485WriteNoLock(const uint8_t* data, size_t len) {
  if (!kRs485AutoDirection) {
    digitalWrite(kRs485DeRePin, HIGH);
    delayMicroseconds(50);
  }
  Rs485.write(data, len);
  Rs485.flush();
  if (!kRs485AutoDirection) {
    delayMicroseconds(50);
    digitalWrite(kRs485DeRePin, LOW);
  }
}

static bool rs485Lock(uint32_t timeoutMs) {
  if (!g_rs485_mutex) return true;
  return xSemaphoreTake(g_rs485_mutex, pdMS_TO_TICKS(timeoutMs)) == pdTRUE;
}

static void rs485Unlock() {
  if (g_rs485_mutex) xSemaphoreGive(g_rs485_mutex);
}

static void rs485Write(const uint8_t* data, size_t len) {
  if (!rs485Lock(kRs485MutexTimeoutMs)) {
    logbuf::println("rs485Write: mutex timeout");
    return;
  }
  rs485WriteNoLock(data, len);
  rs485Unlock();
}

static void rs485DrainInput() {
  while (Rs485.available()) (void)Rs485.read();
}

static bool pelcoDReadReply(uint8_t expectedCmd2, uint16_t& outRaw) {
  const uint32_t deadline = millis() + kPelcoQueryTimeoutMs;
  uint8_t buf[7];
  size_t n = 0;
  while (millis() < deadline) {
    while (Rs485.available() && n < sizeof(buf)) {
      buf[n++] = static_cast<uint8_t>(Rs485.read());
    }
    if (n >= sizeof(buf)) {
      // resync: find 0xFF
      size_t start = 0;
      while (start < n && buf[start] != 0xFF) start++;
      if (start > 0 && start < n) {
        memmove(buf, buf + start, n - start);
        n -= start;
      }
      if (n < sizeof(buf)) continue;

      // basic validate
      if (buf[0] != 0xFF) {
        n = 0;
        continue;
      }
      if (buf[1] != kPelcoAddress) {
        n = 0;
        continue;
      }
      if (buf[3] != expectedCmd2) {
        n = 0;
        continue;
      }
      const uint16_t sum = buf[1] + buf[2] + buf[3] + buf[4] + buf[5];
      if (static_cast<uint8_t>(sum & 0xFF) != buf[6]) {
        n = 0;
        continue;
      }
      outRaw = (static_cast<uint16_t>(buf[4]) << 8) | static_cast<uint16_t>(buf[5]);
      return true;
    }
    delay(1);
  }
  return false;
}

static float pelcoRawAngleToSignedDeg(uint16_t raw) {
  float deg = static_cast<float>(raw) / static_cast<float>(kPelcoAngleScale);
  if (raw > 18000) deg = (static_cast<float>(raw) - 36000.0f) / static_cast<float>(kPelcoAngleScale);
  return deg;
}

static bool pelcoDQueryPosition(float& outAzDeg, float& outElDeg) {
  if (kPelcoProtocol != PelcoProtocol::D) return false;
  if (!kPelcoQueryPositionOverRs485) return false;

  if (!rs485Lock(kRs485MutexTimeoutMs)) return false;
  rs485DrainInput();

  // Query pan position: cmd2=0x51, data2=0x01. Reply cmd2=0x59 with MSB/LSB.
  uint8_t qPan[7] = {0xFF, kPelcoAddress, 0x00, 0x51, 0x00, 0x01, 0x00};
  qPan[6] = static_cast<uint8_t>((qPan[1] + qPan[2] + qPan[3] + qPan[4] + qPan[5]) & 0xFF);
  rs485WriteNoLock(qPan, sizeof(qPan));

  uint16_t panRaw = 0;
  bool okPan = pelcoDReadReply(0x59, panRaw);

  // Query tilt position: cmd2=0x53. Reply cmd2=0x5B with MSB/LSB.
  rs485DrainInput();
  uint8_t qTilt[7] = {0xFF, kPelcoAddress, 0x00, 0x53, 0x00, 0x01, 0x00};
  qTilt[6] = static_cast<uint8_t>((qTilt[1] + qTilt[2] + qTilt[3] + qTilt[4] + qTilt[5]) & 0xFF);
  rs485WriteNoLock(qTilt, sizeof(qTilt));

  uint16_t tiltRaw = 0;
  bool okTilt = pelcoDReadReply(0x5B, tiltRaw);

  rs485Unlock();

  if (!okPan || !okTilt) return false;

  // Pan: 0..35999 at 0.01° resolution
  const float panDeg =
      fmodf(static_cast<float>(panRaw) / static_cast<float>(kPelcoAngleScale) + 360.0f, 360.0f);
  outAzDeg = pelcoPanToInternalAz(panDeg);

  const float tiltDeg = pelcoRawAngleToSignedDeg(tiltRaw);
  const float elDevice = kPelcoTiltPositionPositiveIsDown ? -tiltDeg : tiltDeg;
  outElDeg = deviceElToUserEl(elDevice);

  // High-rate polls during motion: avoid flooding the debug log.
  static uint32_t s_last_pelco_pos_log_ms = 0;
  const uint32_t _t = millis();
  if (_t - s_last_pelco_pos_log_ms >= 500u) {
    s_last_pelco_pos_log_ms = _t;
    logbuf::printf(
        "pelco pos raw pan=%u tilt=%u signed_tilt=%.2f el_dev=%.2f el_user=%.2f az=%.2f\n",
        static_cast<unsigned>(panRaw), static_cast<unsigned>(tiltRaw), static_cast<double>(tiltDeg),
        static_cast<double>(elDevice), static_cast<double>(outElDeg), static_cast<double>(outAzDeg));
  }
  return true;
}

// Refresh g_az / g_el from the head so closed-loop error uses the same user-space frame as jog/goto
// (scale/offset applied inside pelcoDQueryPosition). Best-effort if the query fails.
static void trySyncGimbalFromDevice() {
  float az = g_az;
  float el = g_el;
  if (!pelcoDQueryPosition(az, el)) return;
  g_az = az;
  g_el = el;
}

static void applyTarget(float az, float el);
static void applyParkTarget();

static void pelcoSend(uint8_t cmd1, uint8_t cmd2, uint8_t data1, uint8_t data2) {
  if (kPelcoProtocol == PelcoProtocol::P) {
    // Pelco-P (8 bytes): A0 addr data1 data2 data3 data4 AF checksum
    // checksum = XOR of bytes 1..7 (STX..ETX).
    uint8_t addr = (kPelcoAddress > 0) ? static_cast<uint8_t>(kPelcoAddress - 1) : 0;
    uint8_t buf[8];
    buf[0] = 0xA0;
    buf[1] = addr;
    buf[2] = cmd1;
    buf[3] = cmd2;
    buf[4] = data1;
    buf[5] = data2;
    buf[6] = 0xAF;
    uint8_t cks = 0;
    for (int i = 0; i < 7; i++) cks ^= buf[i];
    buf[7] = cks;
    rs485Write(buf, sizeof(buf));
  } else {
    // Pelco-D (7 bytes): FF addr cmd1 cmd2 data1 data2 checksum
    // checksum = SUM of bytes 2..6 (addr..data2), low 8 bits.
    uint8_t buf[7];
    buf[0] = 0xFF;
    buf[1] = kPelcoAddress;
    buf[2] = cmd1;
    buf[3] = cmd2;
    buf[4] = data1;
    buf[5] = data2;
    uint16_t sum = buf[1] + buf[2] + buf[3] + buf[4] + buf[5];
    buf[6] = static_cast<uint8_t>(sum & 0xFF);
    rs485Write(buf, sizeof(buf));
  }
}

static bool g_stop_sent = false;
static void pelcoStop() { pelcoSend(0x00, 0x00, 0x00, 0x00); }

static void pelcoStopOnce() {
  if (g_stop_sent) return;
  pelcoStop();
  g_stop_sent = true;
}

static uint8_t mapSpeedToPelco(int speed1to100) {
  if (speed1to100 < 1) speed1to100 = 1;
  if (speed1to100 > 100) speed1to100 = 100;
  int p = (speed1to100 * 63) / 100;
  if (p < 1) p = 1;
  if (p > 63) p = 63;
  return static_cast<uint8_t>(p);
}

static void applyJogPelco(int dir, int speed1to100) {
  const uint8_t sp = mapSpeedToPelco(speed1to100);
  uint8_t cmd2 = 0;
  uint8_t pan = 0;
  uint8_t tilt = 0;

  if (dir & kMoveLeft) {
    cmd2 |= kPelcoPanLeft;
    pan = sp;
  } else if (dir & kMoveRight) {
    cmd2 |= kPelcoPanRight;
    pan = sp;
  }

  if (dir & kMoveUp) {
    pelcoApplyTiltCmdForUserElError(cmd2, +1.0f);
    tilt = sp;
  } else if (dir & kMoveDown) {
    pelcoApplyTiltCmdForUserElError(cmd2, -1.0f);
    tilt = sp;
  }

  if (cmd2 == 0) {
    pelcoStopOnce();
    return;
  }
  pelcoMaybeSwapTiltCmd(cmd2);
  g_stop_sent = false;
  pelcoSend(0x00, cmd2, pan, tilt);
}

static void controlTask(void* /*param*/) {
  logbuf::println("ControlTask Begin");
  TickType_t last = xTaskGetTickCount();
  uint32_t last_pos_query_ms = 0;
  uint32_t last_pos_change_ms = 0;
  float last_az = g_az;
  float last_el = g_el;
  uint32_t query_fail_count = 0;
  float prev_track_target_az = 0.0f;
  float prev_track_target_el = 0.0f;
  bool prev_track_valid = false;
  uint32_t last_jog_query_ms = 0;
  for (;;) {
    vTaskDelayUntil(&last, pdMS_TO_TICKS(kControlPeriodMs));
    const float dt = static_cast<float>(kControlPeriodMs) / 1000.0f;
    const uint32_t now_ms = millis();

    if (g_move_dir != 0) {
      applyJogPelco(g_move_dir, g_move_speed);
      const float azrate = kAzRateDegPerSec * (mapSpeedToPelco(g_move_speed) / 63.0f);
      const float elrate = kElRateDegPerSec * (mapSpeedToPelco(g_move_speed) / 63.0f);
      if (g_move_dir & kMoveLeft) {
        g_az -= azrate * dt;
        while (g_az < 0.0f) g_az += 360.0f;
      }
      if (g_move_dir & kMoveRight) {
        g_az += azrate * dt;
        while (g_az >= 360.0f) g_az -= 360.0f;
      }
      if (g_move_dir & kMoveUp) {
        g_el += elrate * dt;
      }
      if (g_move_dir & kMoveDown) {
        g_el -= elrate * dt;
      }
      if (g_move_dir & (kMoveUp | kMoveDown)) {
        g_el = clampUserEl(g_el);
      }
      if (azEndstopsEnabled()) {
        g_az = clampAzToWindow(g_az);
      }
      if (kJogPositionQueryPeriodMs > 0 && (now_ms - last_jog_query_ms) >= kJogPositionQueryPeriodMs) {
        last_jog_query_ms = now_ms;
        (void)pelcoDQueryPosition(g_az, g_el);
      }
      continue;
    }

    if (!g_has_target || g_stopped) {
      prev_track_valid = false;
      pelcoStopOnce();
      continue;
    }

    // Arm failsafe timers from a fresh baseline whenever the *commanded* target changes
    // (or we re-enter tracking). Otherwise last_pos_change_ms can stay old from hours
    // of idle while last_az/el still match g_az/el — "no progress" trips immediately.
    if (!prev_track_valid ||
        fabsf(chooseAzErrorWithEndstops(g_target_az, prev_track_target_az)) > 0.01f ||
        fabsf(g_target_el - prev_track_target_el) > 0.01f) {
      last_pos_change_ms = now_ms;
      last_az = g_az;
      last_el = g_el;
      prev_track_target_az = g_target_az;
      prev_track_target_el = g_target_el;
      prev_track_valid = true;
      query_fail_count = 0;
    }

    // Poll Pelco position every control tick while tracking so reported az/el (HTTP / rotctl `p`)
    // stay reasonably fresh. A 500ms cadence made clients see frozen coordinates until motion ended.
    if (now_ms - last_pos_query_ms >= kControlPeriodMs) {
      last_pos_query_ms = now_ms;
      float az = g_az, el = g_el;
      if (pelcoDQueryPosition(az, el)) {
        query_fail_count = 0;
        g_az = az;
        g_el = el;
        if (azEndstopsEnabled()) g_az = clampAzToWindow(g_az);
      } else {
        query_fail_count++;
      }
    }

    // Progress detection: if az/el aren't changing for too long while target
    // remains far away, stop and clear target.
    const float da = fabsf(normalizeAzError(g_az, last_az));
    const float de = fabsf(g_el - last_el);
    if (da > 0.05f || de > 0.05f) {
      last_pos_change_ms = now_ms;
      last_az = g_az;
      last_el = g_el;
    } else if (last_pos_change_ms == 0) {
      last_pos_change_ms = now_ms;
    }

    float err_az = chooseAzErrorWithEndstops(g_target_az, g_az);
    float err_el = g_target_el - g_el;

    if ((fabsf(err_az) > 2.0f || fabsf(err_el) > 2.0f) &&
        (now_ms - last_pos_change_ms) > failsafeNoProgressMs()) {
      logbuf::printf("failsafe: no progress to target (az_err=%.2f el_err=%.2f). stopping.\n",
                     static_cast<double>(err_az), static_cast<double>(err_el));
      g_has_target = false;
      g_stopped = true;
      pelcoStop();
      g_stop_sent = true;
      continue;
    }

    if (query_fail_count >= kTrackQueryFailLimit) {
      logbuf::printf("failsafe: position query failing. stopping.\n");
      query_fail_count = 0;
      g_has_target = false;
      g_stopped = true;
      pelcoStop();
      g_stop_sent = true;
      continue;
    }

    if (fabsf(err_az) < kAngleEpsilonDeg && fabsf(err_el) < kAngleEpsilonDeg) {
      g_az = g_target_az;
      g_el = g_target_el;
      g_has_target = false;
      pelcoStopOnce();
      continue;
    }

    const float step_az =
        (fabsf(err_az) < kAngleEpsilonDeg)
            ? 0.0f
            : copysignf(fminf(fabsf(err_az), kAzRateDegPerSec * dt), err_az);
    const float step_el =
        (fabsf(err_el) < kAngleEpsilonDeg)
            ? 0.0f
            : copysignf(fminf(fabsf(err_el), kElRateDegPerSec * dt), err_el);

    uint8_t cmd2 = 0;
    uint8_t pan_sp = 0;
    uint8_t tilt_sp = 0;

    int track_max_pan = kMaxPanTiltSpeed;
    int track_max_tilt = kMaxPanTiltSpeed;
    float track_kp_pan = 2.0f;
    float track_kp_tilt = 2.0f;
    int track_min_pan = 1;
    int track_min_tilt = 1;
    trackGetTuning(track_max_pan, track_max_tilt, track_kp_pan, track_kp_tilt, track_min_pan, track_min_tilt);

    if (fabsf(step_az) > 0.0f) {
      pan_sp = static_cast<uint8_t>(fminf(static_cast<float>(track_max_pan), fabsf(err_az) * track_kp_pan));
      if (pan_sp < static_cast<uint8_t>(track_min_pan)) pan_sp = static_cast<uint8_t>(track_min_pan);
      cmd2 |= (step_az > 0.0f) ? kPelcoPanRight : kPelcoPanLeft;
    }

    if (fabsf(step_el) > 0.0f) {
      tilt_sp = static_cast<uint8_t>(fminf(static_cast<float>(track_max_tilt), fabsf(err_el) * track_kp_tilt));
      if (tilt_sp < static_cast<uint8_t>(track_min_tilt)) tilt_sp = static_cast<uint8_t>(track_min_tilt);
      pelcoApplyTiltCmdForUserElError(cmd2, err_el);
    }

    // Do not integrate g_az / g_el here: position must come from pelcoDQueryPosition only.
    // Open-loop integration made err_az/err_el hit the epsilon threshold in software long
    // before the head moved (e.g. +10° step stopping after ~2°).
    if (cmd2 == 0) {
      pelcoStopOnce();
    } else {
      g_stop_sent = false;
      pelcoMaybeSwapTiltCmd(cmd2);
      pelcoSend(0x00, cmd2, pan_sp, tilt_sp);
    }
  }
}

static void sendRprt(WiFiClient& client, int code) {
  client.printf("RPRT %d\n", code);
}

static void fixCommaDecimals(String& s) {
  s.replace(',', '.');
}

static bool parseTwoFloats(const String& args, float& az, float& el) {
  String a = args;
  a.trim();
  fixCommaDecimals(a);
  if (a.length() == 0) return false;
  int i = 0;
  while (i < (int)a.length() && !std::isspace(static_cast<unsigned char>(a[i]))) i++;
  if (i >= (int)a.length()) return false;
  String sa = a.substring(0, i);
  int j = i;
  while (j < (int)a.length() && std::isspace(static_cast<unsigned char>(a[j]))) j++;
  if (j >= (int)a.length()) return false;
  int k = j;
  while (k < (int)a.length() && !std::isspace(static_cast<unsigned char>(a[k]))) k++;
  String sb = a.substring(j, k);
  az = sa.toFloat();
  el = sb.toFloat();
  return true;
}

static bool parseMoveArgs(const String& args, int& dir, int& speed) {
  String a = args;
  a.trim();
  fixCommaDecimals(a);
  int sp = a.indexOf(' ');
  if (sp < 0) return false;
  String s1 = a.substring(0, sp);
  String s2 = a.substring(sp + 1);
  s2.trim();
  s1.trim();
  s1.toUpperCase();

  if (s1 == "LEFT" || s1 == "CCW") dir = kMoveLeft;
  else if (s1 == "RIGHT" || s1 == "CW") dir = kMoveRight;
  else if (s1 == "UP") dir = kMoveUp;
  else if (s1 == "DOWN") dir = kMoveDown;
  else if (s1 == "DOWN_RIGHT" || s1 == "DOWN_CW") dir = kMoveDownRight;
  else if (s1 == "DOWN_LEFT" || s1 == "DOWN_CCW") dir = kMoveDownLeft;
  else if (s1 == "UP_RIGHT" || s1 == "UP_CW") dir = kMoveUpRight;
  else if (s1 == "UP_LEFT" || s1 == "UP_CCW") dir = kMoveUpLeft;
  else
    dir = s1.toInt();

  speed = s2.toInt();
  if (dir == 0) return false;
  if (speed < -1 || speed > 100) return false;
  return true;
}

static void writeDumpState(WiFiClient& client) {
  // Hamlib netrotctl_open reads these limits for rot_set_position / rot_get_position.
  // Elevation on the wire is always kRotctlHamlibEl* (standard 0..90), not user el_min/max.
  double azMin = kDumpStateMinAz;
  double azMax = kDumpStateMaxAz;
  if (azEndstopsEnabled()) {
    float lo = kAzimuthMinDegDefault;
    float hi = kAzimuthMaxDegDefault;
    azGetWindow(lo, hi);
    azMin = lo; // USER az degrees
    azMax = hi; // USER az degrees
  }
  client.print("1\n");
  client.printf("%d\n", kHamlibDumpStateModel);
  client.printf("min_az=%lf\n", azMin);
  client.printf("max_az=%lf\n", azMax);
  client.printf("min_el=%lf\n", static_cast<double>(kRotctlHamlibElMinDeg));
  client.printf("max_el=%lf\n", static_cast<double>(kRotctlHamlibElMaxDeg));
  client.print("south_zero=0\n");
  client.print("rot_type=AzEl\n");
  client.print("done\n");
}

static void cmdStop(WiFiClient& client) {
  g_stopped = true;
  g_has_target = false;
  g_move_dir = 0;
  g_move_speed = 0;
  // Explicit stop request: always transmit STOP (even if already stopped),
  // but still avoid spamming STOP continuously in the idle control loop.
  pelcoStop();
  g_stop_sent = true;
  sendRprt(client, kRigOk);
}

static void cmdStopNoReply() {
  g_stopped = true;
  g_has_target = false;
  g_move_dir = 0;
  g_move_speed = 0;
  pelcoStop();
  g_stop_sent = true;
}

static void handleLine(WiFiClient& client, const String& lineIn) {
  String line = lineIn;
  line.trim();
  if (line.length() == 0) return;

  // Some clients use a leading '+' (extended rotctld-style); NET rotctl does not.
  while (line.length() > 0 && line[0] == '+') {
    line = line.substring(1);
    line.trim();
  }
  if (line.length() == 0) return;

  if (line[0] == '#') return;

  logbuf::printf("rotctl: %s\n", line.c_str());

  if (g_estop) {
    // E-stop latched: do not accept any commands on rotctl port.
    sendRprt(client, kRigEnavail);
    return;
  }

  if (line.length() == 1 && (line[0] == 'q' || line[0] == 'Q')) {
    client.stop();
    return;
  }

  String rest;
  char sc = line[0];

  if (sc == '\\' && line.length() > 1) {
    int sp = line.indexOf(' ');
    String name = (sp < 0) ? line.substring(1) : line.substring(1, sp);
    rest = (sp < 0) ? String() : line.substring(sp + 1);
    rest.trim();
    name.trim();
    name.toLowerCase();

    if (name == "set_pos") {
      float az, elHamlib;
      if (!parseTwoFloats(rest, az, elHamlib)) {
        sendRprt(client, kRigEinval);
        return;
      }
      az = normalizeAz0To360(az);
      const float elUser = rotctlElToUserEl(elHamlib);
      logbuf::printf("rotctl set_pos az_user=%.4f el_hamlib=%.4f -> el_user=%.4f\n",
                     static_cast<double>(az), static_cast<double>(elHamlib),
                     static_cast<double>(elUser));
      applyTarget(az, elUser);
      sendRprt(client, kRigOk);
      return;
    }
    if (name == "get_pos") {
      (void)pelcoDQueryPosition(g_az, g_el);
      client.printf("%.2f\n%.2f\n", static_cast<double>(rawAzToUserAz(g_az)),
                    static_cast<double>(userElToRotctlEl(g_el)));
      return;
    }
    if (name == "stop") {
      cmdStop(client);
      return;
    }
    if (name == "move") {
      int dir, speed;
      if (!parseMoveArgs(rest, dir, speed)) {
        sendRprt(client, kRigEinval);
        return;
      }
      if (speed >= 0) g_last_move_speed = speed;
      const int use_spd = (speed < 0) ? g_last_move_speed : speed;
      g_has_target = false;
      g_stopped = false;
      g_move_dir = dir;
      g_move_speed = use_spd;
      sendRprt(client, kRigOk);
      return;
    }
    if (name == "park") {
      applyParkTarget();
      sendRprt(client, kRigOk);
      return;
    }
    if (name == "dump_state") {
      writeDumpState(client);
      return;
    }
    if (name == "dump_caps") {
      sendRprt(client, kRigEnimpl);
      return;
    }
    sendRprt(client, kRigEnavail);
    return;
  }

  switch (sc) {
    case 'P': {
      String args = line.substring(1);
      args.trim();
      if (args.length() == 0) {
        sendRprt(client, kRigEinval);
        return;
      }
      float az, el;
      if (!parseTwoFloats(args, az, el)) {
        sendRprt(client, kRigEinval);
        return;
      }
      az = normalizeAz0To360(az);
      const float elUser = rotctlElToUserEl(el);
      logbuf::printf("rotctl P az_user=%.4f el_hamlib=%.4f -> el_user=%.4f\n", static_cast<double>(az),
                     static_cast<double>(el), static_cast<double>(elUser));
      applyTarget(az, elUser);
      sendRprt(client, kRigOk);
      return;
    }
    case 'p':
      if (line.length() != 1) {
        sendRprt(client, kRigEinval);
        return;
      }
      {
        (void)pelcoDQueryPosition(g_az, g_el);
        client.printf("%.2f\n%.2f\n", static_cast<double>(rawAzToUserAz(g_az)),
                      static_cast<double>(userElToRotctlEl(g_el)));
      }
      return;

    case 'S':
      if (line.length() != 1) {
        sendRprt(client, kRigEinval);
        return;
      }
      cmdStop(client);
      return;

    case 'M': {
      if (line.length() < 3 || line[1] != ' ') {
        sendRprt(client, kRigEinval);
        return;
      }
      int dir, speed;
      if (!parseMoveArgs(line.substring(2), dir, speed)) {
        sendRprt(client, kRigEinval);
        return;
      }
      if (speed >= 0) g_last_move_speed = speed;
      const int use_spd = (speed < 0) ? g_last_move_speed : speed;
      g_has_target = false;
      g_stopped = false;
      g_move_dir = dir;
      g_move_speed = use_spd;
      sendRprt(client, kRigOk);
      return;
    }

    case 'K':
      if (line.length() != 1) {
        sendRprt(client, kRigEinval);
        return;
      }
      applyParkTarget();
      sendRprt(client, kRigOk);
      return;

    case 'R': {
      if (line.length() < 3 || line[1] != ' ') {
        sendRprt(client, kRigEinval);
        return;
      }
      int rst = line.substring(2).toInt();
      (void)rst;
      cmdStop(client);
      return;
    }

    case '_':
      if (line.length() != 1) {
        sendRprt(client, kRigEinval);
        return;
      }
      client.printf("%s\n", kRotctlGetInfoModel);
      return;

    case '1':
      if (line.length() != 1) {
        sendRprt(client, kRigEinval);
        return;
      }
      sendRprt(client, kRigEnimpl);
      return;

    default:
      sendRprt(client, kRigEnavail);
      return;
  }
}

static void tcpLoop() {
  WiFiServer server(kRotctldPort);
  server.begin();
  logbuf::printf("rotctld listening on %s:%u\n", WiFi.localIP().toString().c_str(),
                 static_cast<unsigned>(kRotctldPort));

  for (;;) {
    WiFiClient client = server.available();
    if (!client) {
      delay(10);
      continue;
    }
    logbuf::println("client connected");
    String buf;
    while (client.connected()) {
      while (client.available()) {
        char ch = static_cast<char>(client.read());
        if (ch == '\n') {
          handleLine(client, buf);
          buf = "";
        } else if (ch != '\r') {
          buf += ch;
          if (buf.length() > 256) buf.remove(0, buf.length() - 256);
        }
      }
      delay(1);
    }
    client.stop();
    logbuf::println("client disconnected");
  }
}

static void tcpTask(void* /*param*/) {
  tcpLoop();
}

static void httpWriteSimple(WiFiClient& client, const char* status, const char* contentType,
                            const char* body) {
  client.printf("HTTP/1.1 %s\r\n", status);
  client.print("Connection: close\r\n");
  client.printf("Content-Type: %s\r\n", contentType);
  client.printf("Content-Length: %u\r\n", static_cast<unsigned>(strlen(body)));
  client.print("\r\n");
  client.print(body);
}

static void httpWriteProgmem(WiFiClient& client, const char* status, const char* contentType,
                             const char* body) {
  const size_t len = strlen(body);
  client.printf("HTTP/1.1 %s\r\n", status);
  client.print("Connection: close\r\n");
  client.printf("Content-Type: %s\r\n", contentType);
  client.printf("Content-Length: %u\r\n", static_cast<unsigned>(len));
  client.print("\r\n");

  client.write(reinterpret_cast<const uint8_t*>(body), len);
}

static void applyTarget(float az, float el) {
  trySyncGimbalFromDevice();
  // az argument is USER azimuth degrees.
  az = normalizeAz0To360(az);
  const float raw = clampAzToWindow(userAzToRawAz(az));
  el = clampUserEl(el);
  logbuf::printf("applyTarget az_user=%.2f (raw=%.2f) el_user=%.2f (Pelco el_device~%.2f)\n",
                 static_cast<double>(az), static_cast<double>(raw), static_cast<double>(el),
                 static_cast<double>(userElToDeviceEl(el)));
  g_move_dir = 0;
  g_target_az = raw;
  g_target_el = el;
  g_has_target = true;
  g_stopped = false;
}

static void applyParkTarget() {
  float paz = kParkAzimuth;
  float pel = kParkElevation;
  portENTER_CRITICAL(&g_el_cfg_mux);
  paz = g_cfg_park_az_deg;
  pel = g_cfg_park_el_deg;
  portEXIT_CRITICAL(&g_el_cfg_mux);
  // park_el is stored as 0..90° dial (same as HTTP goto / Hamlib wire).
  applyTarget(paz, rotctlElToUserEl(pel));
}

static bool parseJsonNumber(const String& body, const char* key, float& out) {
  int k = body.indexOf(key);
  if (k < 0) return false;
  int c = body.indexOf(':', k);
  if (c < 0) return false;
  int i = c + 1;
  while (i < (int)body.length() && (body[i] == ' ' || body[i] == '\t' || body[i] == '\r' || body[i] == '\n'))
    i++;
  int j = i;
  while (j < (int)body.length()) {
    char ch = body[j];
    if ((ch >= '0' && ch <= '9') || ch == '-' || ch == '+' || ch == '.' || ch == 'e' || ch == 'E') {
      j++;
      continue;
    }
    break;
  }
  if (j <= i) return false;
  out = body.substring(i, j).toFloat();
  return true;
}

// Parses only keys like "az": / "el": so longer keys (el_min_deg) cannot steal the match.
static bool parseJsonColonNumber(const String& body, const char* keyColon, float& out) {
  const int k = body.indexOf(keyColon);
  if (k < 0) return false;
  int i = k + static_cast<int>(strlen(keyColon));
  while (i < (int)body.length() &&
         std::isspace(static_cast<unsigned char>(body[i])))
    i++;
  int j = i;
  while (j < (int)body.length()) {
    const char ch = body[j];
    if ((ch >= '0' && ch <= '9') || ch == '-' || ch == '+' || ch == '.' || ch == 'e' || ch == 'E') {
      j++;
      continue;
    }
    break;
  }
  if (j <= i) return false;
  out = body.substring(i, j).toFloat();
  return true;
}

static bool parseJsonBoolField(const String& body, const char* key, bool& out, bool& found) {
  found = false;
  const int k = body.indexOf(key);
  if (k < 0) return true;
  found = true;
  const int c = body.indexOf(':', k);
  if (c < 0) return false;
  int i = c + 1;
  while (i < (int)body.length() && std::isspace(static_cast<unsigned char>(body[i]))) i++;
  if (i >= (int)body.length()) return false;
  String tail = body.substring(i);
  tail.trim();
  String tl = tail;
  tl.toLowerCase();
  if (tl.startsWith("true")) {
    out = true;
    return true;
  }
  if (tl.startsWith("false")) {
    out = false;
    return true;
  }
  out = (tail.toFloat() != 0.0f);
  return true;
}

static bool parseJsonString(const String& body, const char* key, String& out) {
  int k = body.indexOf(key);
  if (k < 0) return false;
  int c = body.indexOf(':', k);
  if (c < 0) return false;
  int i = c + 1;
  while (i < (int)body.length() && (body[i] == ' ' || body[i] == '\t' || body[i] == '\r' || body[i] == '\n'))
    i++;
  if (i >= (int)body.length() || body[i] != '"') return false;
  i++;
  int j = body.indexOf('"', i);
  if (j < 0) return false;
  out = body.substring(i, j);
  return true;
}

static String httpReadBody(WiFiClient& client, int contentLength) {
  String body;
  if (contentLength > 0) {
    // Never block forever waiting for bytes; browsers will retry/timeout and we'd stall the UI.
    // Allow enough time for WiFi jitter but keep requests snappy.
    if (contentLength > 4096) contentLength = 4096;
    body.reserve(static_cast<unsigned>(contentLength));
    const uint32_t deadline = millis() + 500;
    while (client.connected() && body.length() < contentLength) {
      if (millis() > deadline) break;
      while (client.available() && body.length() < contentLength) {
        body += static_cast<char>(client.read());
      }
      delay(1);
    }
    return body;
  }

  // Some clients may omit Content-Length for tiny JSON; read whatever is available
  // for a short window.
  const uint32_t deadline = millis() + 50;
  while (client.connected() && millis() < deadline) {
    while (client.available()) {
      body += static_cast<char>(client.read());
    }
    if (!client.available()) delay(1);
  }
  return body;
}

static void httpHandleClient(WiFiClient& client) {
  // Minimal HTTP/1.1 request parse: read first line only (method path version).
  String line = client.readStringUntil('\n');
  line.trim();
  if (line.length() == 0) {
    httpWriteSimple(client, "400 Bad Request", "text/plain; charset=utf-8", "bad request\n");
    return;
  }

  int sp1 = line.indexOf(' ');
  int sp2 = (sp1 >= 0) ? line.indexOf(' ', sp1 + 1) : -1;
  String method = (sp1 >= 0) ? line.substring(0, sp1) : String();
  String path = (sp1 >= 0 && sp2 >= 0) ? line.substring(sp1 + 1, sp2) : String();

  // Drain headers.
  int contentLength = 0;
  while (client.connected()) {
    String h = client.readStringUntil('\n');
    h.trim();
    if (h.length() == 0) break;
    String hu = h;
    hu.toLowerCase();
    if (hu.startsWith("content-length:")) {
      contentLength = h.substring(strlen("Content-Length:")).toInt();
    }
  }

  if (method == "GET" && (path == "/" || path.startsWith("/?"))) {
    httpWriteProgmem(client, "200 OK", "text/html; charset=utf-8", kIndexHtml);
    return;
  }
  if (method == "GET" && path == "/favicon.svg") {
    httpWriteProgmem(client, "200 OK", "image/svg+xml", kFaviconSvg);
    return;
  }

  if (method == "GET" && path == "/api/config") {
    char buf[640];
    float scale = 1.0f;
    float off = 0.0f;
    float lo = kElevationMinDegDefault;
    float hi = kElevationMaxDegDefault;
    bool tilt_inv = false;
    bool pan_inv180 = kAzimuthPanInvert180Default;
    float park_az = kParkAzimuth;
    float park_el = kParkElevation;
    bool az_endstops = kAzimuthEndstopsDefault;
    float az_min = kAzimuthMinDegDefault;
    float az_max = kAzimuthMaxDegDefault;
    float az_off = 0.0f;
    int trk_max_p = kMaxPanTiltSpeed;
    int trk_max_t = kMaxPanTiltSpeed;
    float trk_kp_p = 2.0f;
    float trk_kp_t = 2.0f;
    int trk_min_p = 6;
    int trk_min_t = 6;
    uint32_t fs_np_ms = 4000;
    portENTER_CRITICAL(&g_el_cfg_mux);
    scale = g_cfg_elevation_scale;
    off = g_cfg_elevation_offset_deg;
    lo = g_cfg_elevation_min_deg;
    hi = g_cfg_elevation_max_deg;
    tilt_inv = g_cfg_pelco_tilt_cmd_invert;
    pan_inv180 = g_cfg_az_pan_invert_180;
    park_az = g_cfg_park_az_deg;
    park_el = g_cfg_park_el_deg;
    az_endstops = g_cfg_az_endstops;
    az_min = g_cfg_az_min_deg;
    az_max = g_cfg_az_max_deg;
    az_off = g_cfg_az_offset_deg;
    trk_max_p = g_cfg_track_max_pan;
    trk_max_t = g_cfg_track_max_tilt;
    trk_kp_p = g_cfg_track_kp_pan;
    trk_kp_t = g_cfg_track_kp_tilt;
    trk_min_p = g_cfg_track_min_pan;
    trk_min_t = g_cfg_track_min_tilt;
    fs_np_ms = g_cfg_failsafe_no_progress_ms;
    portEXIT_CRITICAL(&g_el_cfg_mux);
    snprintf(
        buf, sizeof(buf),
        "{\"ok\":true,\"el_scale\":%.0f,\"el_offset_deg\":%.2f,\"el_min_deg\":%.2f,\"el_max_deg\":%.2f,"
        "\"tilt_cmd_invert\":%s,\"az_pan_invert_180\":%s,\"park_az_deg\":%.2f,\"park_el_deg\":%.2f,"
        "\"az_endstops\":%s,\"az_min_deg\":%.2f,\"az_max_deg\":%.2f,\"az_offset_deg\":%.2f,"
        "\"track_max_pan\":%d,\"track_max_tilt\":%d,\"track_kp_pan\":%.2f,\"track_kp_tilt\":%.2f,"
        "\"track_min_pan\":%d,\"track_min_tilt\":%d,\"failsafe_no_progress_ms\":%u}\n",
        static_cast<double>(scale), static_cast<double>(off), static_cast<double>(lo),
        static_cast<double>(hi), tilt_inv ? "true" : "false", pan_inv180 ? "true" : "false",
        static_cast<double>(park_az), static_cast<double>(park_el), az_endstops ? "true" : "false",
        static_cast<double>(az_min), static_cast<double>(az_max), static_cast<double>(az_off),
        trk_max_p, trk_max_t, static_cast<double>(trk_kp_p), static_cast<double>(trk_kp_t), trk_min_p,
        trk_min_t, static_cast<unsigned>(fs_np_ms));
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", buf);
    return;
  }

  if (method == "POST" && path == "/api/config") {
    String body = httpReadBody(client, contentLength);
    float scale = kElevationUserScaleDefault;
    float off = kElevationUserOffsetDegDefault;
    float lo = kElevationMinDegDefault;
    float hi = kElevationMaxDegDefault;
    bool tilt_inv = false;
    bool pan_inv180 = kAzimuthPanInvert180Default;
    float park_az = kParkAzimuth;
    float park_el = kParkElevation;
    bool az_endstops = kAzimuthEndstopsDefault;
    float az_min = kAzimuthMinDegDefault;
    float az_max = kAzimuthMaxDegDefault;
    float az_off = 0.0f;
    int trk_max_p = kMaxPanTiltSpeed;
    int trk_max_t = kMaxPanTiltSpeed;
    float trk_kp_p = 2.0f;
    float trk_kp_t = 2.0f;
    int trk_min_p = 6;
    int trk_min_t = 6;
    uint32_t fs_np_ms = 4000;
    portENTER_CRITICAL(&g_el_cfg_mux);
    scale = g_cfg_elevation_scale;
    off = g_cfg_elevation_offset_deg;
    lo = g_cfg_elevation_min_deg;
    hi = g_cfg_elevation_max_deg;
    tilt_inv = g_cfg_pelco_tilt_cmd_invert;
    pan_inv180 = g_cfg_az_pan_invert_180;
    park_az = g_cfg_park_az_deg;
    park_el = g_cfg_park_el_deg;
    az_endstops = g_cfg_az_endstops;
    az_min = g_cfg_az_min_deg;
    az_max = g_cfg_az_max_deg;
    az_off = g_cfg_az_offset_deg;
    trk_max_p = g_cfg_track_max_pan;
    trk_max_t = g_cfg_track_max_tilt;
    trk_kp_p = g_cfg_track_kp_pan;
    trk_kp_t = g_cfg_track_kp_tilt;
    trk_min_p = g_cfg_track_min_pan;
    trk_min_t = g_cfg_track_min_tilt;
    fs_np_ms = g_cfg_failsafe_no_progress_ms;
    portEXIT_CRITICAL(&g_el_cfg_mux);

    bool any = false;
    if (jsonKeyPresent(body, "\"el_scale\"")) {
      float v = 0.0f;
      if (!parseJsonNumber(body, "\"el_scale\"", v)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      if (fabsf(fabsf(v) - 1.0f) > 0.05f) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_scale\"}\n");
        return;
      }
      scale = (v >= 0.0f) ? 1.0f : -1.0f;
      any = true;
    }
    if (jsonKeyPresent(body, "\"el_offset_deg\"")) {
      float v = 0.0f;
      if (!parseJsonNumber(body, "\"el_offset_deg\"", v)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      if (v < -90.0f || v > 90.0f) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_offset\"}\n");
        return;
      }
      off = v;
      any = true;
    }
    if (jsonKeyPresent(body, "\"el_min_deg\"")) {
      float v = 0.0f;
      if (!parseJsonNumber(body, "\"el_min_deg\"", v)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      if (v < -90.0f || v > 90.0f) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_min\"}\n");
        return;
      }
      lo = v;
      any = true;
    }
    if (jsonKeyPresent(body, "\"el_max_deg\"")) {
      float v = 0.0f;
      if (!parseJsonNumber(body, "\"el_max_deg\"", v)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      if (v < -90.0f || v > 90.0f) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_max\"}\n");
        return;
      }
      hi = v;
      any = true;
    }

    bool tilt_found = false;
    if (!parseJsonBoolField(body, "\"tilt_cmd_invert\"", tilt_inv, tilt_found)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_json\"}\n");
      return;
    }
    if (tilt_found) any = true;

    bool pan_inv_found = false;
    if (!parseJsonBoolField(body, "\"az_pan_invert_180\"", pan_inv180, pan_inv_found)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_json\"}\n");
      return;
    }
    if (pan_inv_found) any = true;

    if (jsonKeyPresent(body, "\"track_max_pan\"")) {
      float v = 0.0f;
      if (!parseJsonNumber(body, "\"track_max_pan\"", v)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      const int vi = static_cast<int>(lroundf(v));
      if (vi < 1 || vi > 63) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_track_max_pan\"}\n");
        return;
      }
      trk_max_p = vi;
      any = true;
    }
    if (jsonKeyPresent(body, "\"track_max_tilt\"")) {
      float v = 0.0f;
      if (!parseJsonNumber(body, "\"track_max_tilt\"", v)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      const int vi = static_cast<int>(lroundf(v));
      if (vi < 1 || vi > 63) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_track_max_tilt\"}\n");
        return;
      }
      trk_max_t = vi;
      any = true;
    }
    if (jsonKeyPresent(body, "\"track_kp_pan\"")) {
      float v = 0.0f;
      if (!parseJsonNumber(body, "\"track_kp_pan\"", v)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      if (v < 0.1f || v > 50.0f) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_track_kp_pan\"}\n");
        return;
      }
      trk_kp_p = v;
      any = true;
    }
    if (jsonKeyPresent(body, "\"track_kp_tilt\"")) {
      float v = 0.0f;
      if (!parseJsonNumber(body, "\"track_kp_tilt\"", v)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      if (v < 0.1f || v > 50.0f) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_track_kp_tilt\"}\n");
        return;
      }
      trk_kp_t = v;
      any = true;
    }

    if (jsonKeyPresent(body, "\"track_min_pan\"")) {
      float v = 0.0f;
      if (!parseJsonNumber(body, "\"track_min_pan\"", v)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      const int vi = static_cast<int>(lroundf(v));
      if (vi < 1 || vi > 63) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_track_min_pan\"}\n");
        return;
      }
      trk_min_p = vi;
      any = true;
    }
    if (jsonKeyPresent(body, "\"track_min_tilt\"")) {
      float v = 0.0f;
      if (!parseJsonNumber(body, "\"track_min_tilt\"", v)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      const int vi = static_cast<int>(lroundf(v));
      if (vi < 1 || vi > 63) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_track_min_tilt\"}\n");
        return;
      }
      trk_min_t = vi;
      any = true;
    }

    bool az_end_found = false;
    if (!parseJsonBoolField(body, "\"az_endstops\"", az_endstops, az_end_found)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_json\"}\n");
      return;
    }
    if (az_end_found) any = true;

    if (jsonKeyPresent(body, "\"az_offset_deg\"")) {
      float v = 0.0f;
      if (!parseJsonNumber(body, "\"az_offset_deg\"", v)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      if (v < -360.0f || v > 360.0f) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_az_offset\"}\n");
        return;
      }
      az_off = v;
      any = true;
    }

    if (jsonKeyPresent(body, "\"failsafe_no_progress_ms\"")) {
      float v = 0.0f;
      if (!parseJsonNumber(body, "\"failsafe_no_progress_ms\"", v)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      const uint32_t vi = static_cast<uint32_t>(lroundf(v));
      if (vi < 500 || vi > 30000) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_failsafe_ms\"}\n");
        return;
      }
      fs_np_ms = vi;
      any = true;
    }

    if (jsonKeyPresent(body, "\"az_min_deg\"")) {
      float v = 0.0f;
      if (!parseJsonNumber(body, "\"az_min_deg\"", v)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      if (v < 0.0f || v > 360.0f) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_az_min\"}\n");
        return;
      }
      az_min = v;
      any = true;
    }
    if (jsonKeyPresent(body, "\"az_max_deg\"")) {
      float v = 0.0f;
      if (!parseJsonNumber(body, "\"az_max_deg\"", v)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      if (v < 0.0f || v > 360.0f) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_az_max\"}\n");
        return;
      }
      az_max = v;
      any = true;
    }

    if (jsonKeyPresent(body, "\"park_az_deg\"")) {
      float v = 0.0f;
      if (!parseJsonNumber(body, "\"park_az_deg\"", v)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      park_az = fmodf(v + 3600.0f, 360.0f);
      any = true;
    }
    if (jsonKeyPresent(body, "\"park_el_deg\"")) {
      float v = 0.0f;
      if (!parseJsonNumber(body, "\"park_el_deg\"", v)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      if (v < -90.0f || v > 90.0f) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_park_el\"}\n");
        return;
      }
      park_el = v;
      any = true;
    }

    if (!any) {
      httpWriteSimple(client, "200 OK", "application/json; charset=utf-8",
                      "{\"ok\":true,\"note\":\"no_keys\"}\n");
      return;
    }
    if (lo >= hi) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_range\"}\n");
      return;
    }
    if (az_endstops && !(az_max > az_min)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_az_range\"}\n");
      return;
    }

    portENTER_CRITICAL(&g_el_cfg_mux);
    g_cfg_elevation_scale = scale;
    g_cfg_elevation_offset_deg = off;
    g_cfg_elevation_min_deg = lo;
    g_cfg_elevation_max_deg = hi;
    g_cfg_pelco_tilt_cmd_invert = tilt_inv;
    g_cfg_park_az_deg = park_az;
    g_cfg_park_el_deg = park_el;
    g_cfg_az_endstops = az_endstops;
    g_cfg_az_min_deg = az_min;
    g_cfg_az_max_deg = az_max;
    g_cfg_az_offset_deg = az_off;
    g_cfg_az_pan_invert_180 = pan_inv180;
    g_cfg_track_max_pan = trk_max_p;
    g_cfg_track_max_tilt = trk_max_t;
    g_cfg_track_kp_pan = trk_kp_p;
    g_cfg_track_kp_tilt = trk_kp_t;
    g_cfg_track_min_pan = trk_min_p;
    g_cfg_track_min_tilt = trk_min_t;
    g_cfg_failsafe_no_progress_ms = fs_np_ms;
    portEXIT_CRITICAL(&g_el_cfg_mux);
    persistElCfgToPrefs();
    clampLiveElStateToLimits();
    clampLiveAzStateToLimits();
    logbuf::printf(
        "http config saved: scale=%.0f off=%.2f min=%.2f max=%.2f tilt_inv=%d park_az=%.2f park_el=%.2f az_endstops=%d az_min=%.2f az_max=%.2f trk_max_p=%d trk_max_t=%d trk_kp_p=%.2f trk_kp_t=%.2f trk_min_p=%d trk_min_t=%d fs_np_ms=%u\n",
        static_cast<double>(scale), static_cast<double>(off), static_cast<double>(lo),
        static_cast<double>(hi), tilt_inv ? 1 : 0, static_cast<double>(park_az),
        static_cast<double>(park_el), az_endstops ? 1 : 0, static_cast<double>(az_min),
        static_cast<double>(az_max), trk_max_p, trk_max_t, static_cast<double>(trk_kp_p),
        static_cast<double>(trk_kp_t), trk_min_p, trk_min_t, static_cast<unsigned>(fs_np_ms));
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "GET" && path == "/api/status") {
    char buf[860];
    const float az = rawAzToUserAz(g_az);
    const float el = userElToRotctlEl(g_el);
    const float tgtEl = userElToRotctlEl(g_target_el);
    float lo = kElevationMinDegDefault;
    float hi = kElevationMaxDegDefault;
    float scale = 1.0f;
    float off = 0.0f;
    bool tilt_inv = false;
    bool pan_inv180 = kAzimuthPanInvert180Default;
    float park_az = kParkAzimuth;
    float park_el = kParkElevation;
    bool az_endstops = kAzimuthEndstopsDefault;
    float az_min = kAzimuthMinDegDefault;
    float az_max = kAzimuthMaxDegDefault;
    float az_off = 0.0f;
    int trk_max_p = kMaxPanTiltSpeed;
    int trk_max_t = kMaxPanTiltSpeed;
    float trk_kp_p = 2.0f;
    float trk_kp_t = 2.0f;
    int trk_min_p = 6;
    int trk_min_t = 6;
    uint32_t fs_np_ms = 4000;
    portENTER_CRITICAL(&g_el_cfg_mux);
    lo = g_cfg_elevation_min_deg;
    hi = g_cfg_elevation_max_deg;
    scale = g_cfg_elevation_scale;
    off = g_cfg_elevation_offset_deg;
    tilt_inv = g_cfg_pelco_tilt_cmd_invert;
    pan_inv180 = g_cfg_az_pan_invert_180;
    park_az = g_cfg_park_az_deg;
    park_el = g_cfg_park_el_deg;
    az_endstops = g_cfg_az_endstops;
    az_min = g_cfg_az_min_deg;
    az_max = g_cfg_az_max_deg;
    az_off = g_cfg_az_offset_deg;
    trk_max_p = g_cfg_track_max_pan;
    trk_max_t = g_cfg_track_max_tilt;
    trk_kp_p = g_cfg_track_kp_pan;
    trk_kp_t = g_cfg_track_kp_tilt;
    trk_min_p = g_cfg_track_min_pan;
    trk_min_t = g_cfg_track_min_tilt;
    fs_np_ms = g_cfg_failsafe_no_progress_ms;
    portEXIT_CRITICAL(&g_el_cfg_mux);
    const int n = snprintf(
        buf, sizeof(buf),
        "{\"az\":%.2f,\"el\":%.2f,\"target_az\":%.2f,\"target_el\":%.2f,"
        "\"has_target\":%s,\"stopped\":%s,\"jogging\":%s,\"estop\":%s,"
        "\"el_min\":%.2f,\"el_max\":%.2f,\"el_scale\":%.0f,\"el_offset\":%.2f,"
        "\"tilt_cmd_invert\":%s,\"park_az_deg\":%.2f,\"park_el_deg\":%.2f,"
        "\"az_endstops\":%s,\"az_min\":%.2f,\"az_max\":%.2f,\"az_offset_deg\":%.2f,"
        "\"track_max_pan\":%d,\"track_max_tilt\":%d,\"track_kp_pan\":%.2f,\"track_kp_tilt\":%.2f,"
        "\"track_min_pan\":%d,\"track_min_tilt\":%d,\"failsafe_no_progress_ms\":%u}\n",
        static_cast<double>(az), static_cast<double>(el), static_cast<double>(rawAzToUserAz(g_target_az)),
        static_cast<double>(tgtEl), g_has_target ? "true" : "false",
        g_stopped ? "true" : "false", (g_move_dir != 0) ? "true" : "false", g_estop ? "true" : "false",
        static_cast<double>(lo), static_cast<double>(hi), static_cast<double>(scale),
        static_cast<double>(off), tilt_inv ? "true" : "false", static_cast<double>(park_az),
        static_cast<double>(park_el), az_endstops ? "true" : "false", static_cast<double>(az_min),
        static_cast<double>(az_max), static_cast<double>(az_off), trk_max_p, trk_max_t,
        static_cast<double>(trk_kp_p), static_cast<double>(trk_kp_t), trk_min_p, trk_min_t,
        static_cast<unsigned>(fs_np_ms));
    (void)n;
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", buf);
    return;
  }

  if (method == "POST" && path == "/api/estop/on") {
    g_estop = true;
    cmdStopNoReply();
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }
  if (method == "POST" && path == "/api/estop/off") {
    g_estop = false;
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "POST" && path == "/api/stop") {
    cmdStopNoReply();
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "POST" && path == "/api/az/zero") {
    if (g_estop) {
      httpWriteSimple(client, "423 Locked", "application/json; charset=utf-8", "{\"ok\":false,\"error\":\"estop\"}\n");
      return;
    }

    String body = httpReadBody(client, contentLength);
    float margin = 0.0f;
    (void)parseJsonNumber(body, "\"margin_deg\"", margin);
    if (margin < 0.0f || margin > 45.0f) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_margin\"}\n");
      return;
    }

    float rawAz = g_az;
    float rawEl = g_el;
    if (pelcoDQueryPosition(rawAz, rawEl)) {
      g_az = rawAz;
      g_el = rawEl;
    } else {
      rawAz = g_az;
    }

    // We want: rawAzToUserAz(rawAz) == 0 after applying a delta to az_offset_deg.
    const float userNow = rawAzToUserAz(rawAz);
    const float delta = normalizeAzError(0.0f, userNow); // signed delta bringing userNow to 0

    float curMin = kAzimuthMinDegDefault;
    float curMax = kAzimuthMaxDegDefault;
    azGetWindow(curMin, curMax);

    portENTER_CRITICAL(&g_el_cfg_mux);
    g_cfg_az_offset_deg = g_cfg_az_offset_deg + delta;
    // Shift numeric window with the same delta to preserve the same physical window.
    g_cfg_az_min_deg = normalizeAz0To360(curMin + delta);
    g_cfg_az_max_deg = normalizeAz0To360(curMax + delta);
    portEXIT_CRITICAL(&g_el_cfg_mux);

    // Optional: keep a margin away from the stop by nudging min/max inwards.
    if (margin > 0.0f) {
      portENTER_CRITICAL(&g_el_cfg_mux);
      g_cfg_az_min_deg = normalizeAz0To360(g_cfg_az_min_deg + margin);
      g_cfg_az_max_deg = normalizeAz0To360(g_cfg_az_max_deg - margin);
      portEXIT_CRITICAL(&g_el_cfg_mux);
    }

    // Require a simple non-wrapping window in user space.
    float vMin = kAzimuthMinDegDefault;
    float vMax = kAzimuthMaxDegDefault;
    azGetWindow(vMin, vMax);
    if (!(vMax > vMin)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_az_range\"}\n");
      return;
    }

    persistElCfgToPrefs();
    clampLiveAzStateToLimits();
    float outOff = 0.0f;
    float outMin = kAzimuthMinDegDefault;
    float outMax = kAzimuthMaxDegDefault;
    portENTER_CRITICAL(&g_el_cfg_mux);
    outOff = g_cfg_az_offset_deg;
    outMin = g_cfg_az_min_deg;
    outMax = g_cfg_az_max_deg;
    portEXIT_CRITICAL(&g_el_cfg_mux);

    char out[160];
    snprintf(out, sizeof(out), "{\"ok\":true,\"az_offset_deg\":%.2f,\"az_min_deg\":%.2f,\"az_max_deg\":%.2f}\n",
             static_cast<double>(outOff), static_cast<double>(outMin), static_cast<double>(outMax));
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", out);
    return;
  }

  if (method == "POST" && (path == "/api/az/stop/right" || path == "/api/az/stop/left")) {
    if (g_estop) {
      httpWriteSimple(client, "423 Locked", "application/json; charset=utf-8", "{\"ok\":false,\"error\":\"estop\"}\n");
      return;
    }

    String body = httpReadBody(client, contentLength);
    float margin = 5.0f;
    (void)parseJsonNumber(body, "\"margin_deg\"", margin);
    if (margin < 0.0f || margin > 45.0f) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_margin\"}\n");
      return;
    }

    float rawAz = g_az;
    float rawEl = g_el;
    if (pelcoDQueryPosition(rawAz, rawEl)) {
      g_az = rawAz;
      g_el = rawEl;
    } else {
      rawAz = g_az;
    }

    if (path == "/api/az/stop/right") {
      float displayAz = 0.0f;
      if (!parseJsonNumber(body, "\"display_az\"", displayAz)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      displayAz = normalizeAz0To360(displayAz);

      // Choose offset so current raw position reports as displayAz.
      // Use shortest signed offset to keep the stored number small.
      const float off = normalizeAzError(displayAz, normalizeAz0To360(rawAz));
      const float newMin = normalizeAz0To360(displayAz + margin);

      portENTER_CRITICAL(&g_el_cfg_mux);
      g_cfg_az_offset_deg = off;
      g_cfg_az_endstops = true;
      g_cfg_az_min_deg = newMin;
      portEXIT_CRITICAL(&g_el_cfg_mux);
      persistElCfgToPrefs();
      clampLiveAzStateToLimits();
      float outOff = 0.0f;
      float outMin = kAzimuthMinDegDefault;
      float outMax = kAzimuthMaxDegDefault;
      portENTER_CRITICAL(&g_el_cfg_mux);
      outOff = g_cfg_az_offset_deg;
      outMin = g_cfg_az_min_deg;
      outMax = g_cfg_az_max_deg;
      portEXIT_CRITICAL(&g_el_cfg_mux);

      char out[200];
      snprintf(out, sizeof(out),
               "{\"ok\":true,\"note\":\"right_set\",\"az_offset_deg\":%.2f,\"az_min_deg\":%.2f,\"az_max_deg\":%.2f}\n",
               static_cast<double>(outOff), static_cast<double>(outMin), static_cast<double>(outMax));
      httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", out);
      return;
    }

    // left stop
    const float userNow = rawAzToUserAz(rawAz);
    const float newMax = normalizeAz0To360(userNow - margin);

    float curMin = kAzimuthMinDegDefault;
    float curMax = kAzimuthMaxDegDefault;
    azGetWindow(curMin, curMax);
    // We require a simple non-wrapping window in user space.
    if (!(newMax > curMin)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"max_le_min\"}\n");
      return;
    }

    portENTER_CRITICAL(&g_el_cfg_mux);
    g_cfg_az_endstops = true;
    g_cfg_az_max_deg = newMax;
    portEXIT_CRITICAL(&g_el_cfg_mux);
    persistElCfgToPrefs();
    clampLiveAzStateToLimits();
    float outOff = 0.0f;
    float outMin = kAzimuthMinDegDefault;
    float outMax = kAzimuthMaxDegDefault;
    portENTER_CRITICAL(&g_el_cfg_mux);
    outOff = g_cfg_az_offset_deg;
    outMin = g_cfg_az_min_deg;
    outMax = g_cfg_az_max_deg;
    portEXIT_CRITICAL(&g_el_cfg_mux);

    char out[200];
    snprintf(out, sizeof(out),
             "{\"ok\":true,\"note\":\"left_set\",\"az_offset_deg\":%.2f,\"az_min_deg\":%.2f,\"az_max_deg\":%.2f}\n",
             static_cast<double>(outOff), static_cast<double>(outMin), static_cast<double>(outMax));
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", out);
    return;
  }

  if (method == "POST" && (path == "/api/step" || path == "/api/goto" || path == "/api/park")) {
    if (g_estop) {
      httpWriteSimple(client, "423 Locked", "application/json; charset=utf-8", "{\"ok\":false,\"error\":\"estop\"}\n");
      return;
    }

    if (path == "/api/park") {
      applyParkTarget();
      httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
      return;
    }

    String body = httpReadBody(client, contentLength);

    if (path == "/api/goto") {
      float az = 0.0f, el = 0.0f;
      if (!parseJsonColonNumber(body, "\"az\":", az) || !parseJsonColonNumber(body, "\"el\":", el)) {
        logbuf::printf("http goto bad_json body=%s\n", body.c_str());
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      const float elUser = rotctlElToUserEl(el);
      logbuf::printf("http goto az=%.2f el_dial=%.2f -> el_user=%.2f\n", static_cast<double>(az),
                     static_cast<double>(el), static_cast<double>(elUser));
      applyTarget(az, elUser);
      httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
      return;
    }

    // step: {axis:"az"|"el", dir:+1|-1, step:<deg>}
    float step = 1.0f, dirf = 0.0f;
    bool axisAz = true;
    String axis;
    if (parseJsonString(body, "\"axis\"", axis)) {
      axis.toLowerCase();
      if (axis == "el") axisAz = false;
    }
    (void)parseJsonNumber(body, "\"step\"", step);
    (void)parseJsonNumber(body, "\"dir\"", dirf);
    if (!(dirf > 0.0f || dirf < 0.0f)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_dir\"}\n");
      return;
    }
    if (step != 1.0f && step != 5.0f && step != 10.0f) step = 1.0f;

    float az = rawAzToUserAz(g_az);
    float el = g_el;
    if (pelcoDQueryPosition(az, el)) {
      g_az = az;
      g_el = el;
    }
    az = rawAzToUserAz(g_az);
    float elDial = userElToRotctlEl(g_el);
    if (axisAz) {
      az += (dirf > 0 ? step : -step);
    } else {
      elDial += (dirf > 0 ? step : -step);
      if (elDial < kRotctlHamlibElMinDeg) elDial = kRotctlHamlibElMinDeg;
      if (elDial > kRotctlHamlibElMaxDeg) elDial = kRotctlHamlibElMaxDeg;
    }
    applyTarget(az, rotctlElToUserEl(elDial));
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "GET" && path.startsWith("/api/log")) {
    // Format: /api/log?since=<cursor>
    uint32_t since = 0;
    int q = path.indexOf('?');
    if (q >= 0) {
      String qs = path.substring(q + 1);
      int p = qs.indexOf("since=");
      if (p >= 0) {
        since = static_cast<uint32_t>(qs.substring(p + 6).toInt());
      }
    }
    static char out[1024];
    uint32_t next = since;
    size_t n = logbuf::readSince(since, out, sizeof(out) - 1, next);
    out[n] = 0;

    // Return as plain text with next cursor header.
    client.printf("HTTP/1.1 200 OK\r\n");
    client.print("Connection: close\r\n");
    client.printf("Content-Type: text/plain; charset=utf-8\r\n");
    client.printf("X-Log-Cursor: %u\r\n", static_cast<unsigned>(next));
    client.printf("Content-Length: %u\r\n", static_cast<unsigned>(strlen(out)));
    client.print("\r\n");
    client.print(out);
    return;
  }

  httpWriteSimple(client, "404 Not Found", "text/plain; charset=utf-8", "not found\n");
}

static void httpTask(void* /*param*/) {
  WiFiServer server(80);
  server.begin();
  logbuf::printf("http listening on %s:%u\n", WiFi.localIP().toString().c_str(),
                 static_cast<unsigned>(80));

  for (;;) {
    WiFiClient client = server.available();
    if (!client) {
      delay(10);
      continue;
    }
    httpHandleClient(client);
    client.stop();
  }
}

void rotator_app_setup() {
  Serial.begin(115200);
  logbuf::init();
  logbuf::println("Starting RS485 Setup");

  g_rs485_mutex = xSemaphoreCreateMutex();

  if (!kRs485AutoDirection) {
    logbuf::println(" -RS485 Pin Based Direction");
    pinMode(kRs485DeRePin, OUTPUT);
    digitalWrite(kRs485DeRePin, LOW);
    logbuf::printf(" -RS485 DE/RE GPIO %d\n", kRs485DeRePin);
  }
  logbuf::printf(" -RS485 Serial Setup UART%lu RX GPIO %d TX GPIO %d @ %lu baud\n",
                 static_cast<unsigned long>(kRsSerialPortNum), kRs485RxPin, kRs485TxPin,
                 static_cast<unsigned long>(kRs485Baud));
  Rs485.begin(kRs485Baud, SERIAL_8N1, kRs485RxPin, kRs485TxPin);

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  logbuf::printf("WiFi connecting");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    logbuf::printf(".");
  }
  logbuf::printf("\nWiFi OK, IP %s\n", WiFi.localIP().toString().c_str());

  loadElCfgFromPrefs();

  logbuf::println("Start Control Task");
  xTaskCreate(controlTask, "rotctl", 4096, nullptr, 5, nullptr);

  logbuf::println("Start TCP rotctld Task");
  xTaskCreate(tcpTask, "rotctld", 8192, nullptr, 4, nullptr);

  logbuf::println("Start HTTP Task");
  xTaskCreate(httpTask, "http", 8192, nullptr, 3, nullptr);
}

void rotator_app_loop() {}

