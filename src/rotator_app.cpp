/**
 * ESP32: Hamlib rotctld-compatible TCP -> dual TMC2209 steppers.
 * Compatible with `rotctl -m 2 -r host[:4533]` (NET rotctl).
 */
#include <Arduino.h>
#include <ArduinoOTA.h>
#include <Preferences.h>
#include <Update.h>
#include <WiFi.h>
#include <cctype>
#include <cmath>
#include <cstring>
#include <esp_system.h>

#include "az_motion.h"
#include "bookmarks.h"
#include "config.h"
#include "event_log.h"
#include "favicon_png.h"
#include "limits_home.h"
#include "log_buffer.h"
#include "rotator_app.h"
#include "stepper_motion.h"
#include "web_ui.h"

static constexpr int kRigOk = 0;
static constexpr int kRigEinval = -1;
static constexpr int kRigEnimpl = -4;
static constexpr int kRigEnavail = -11;

static constexpr int kMoveUp = 1 << 1;
static constexpr int kMoveDown = 1 << 2;
static constexpr int kMoveLeft = 1 << 3;
static constexpr int kMoveRight = 1 << 4;
static constexpr int kMoveUpLeft = 1 << 5;
static constexpr int kMoveUpRight = 1 << 6;
static constexpr int kMoveDownLeft = 1 << 7;
static constexpr int kMoveDownRight = 1 << 8;

static float g_target_az = 0.0f;
static float g_target_el = 0.0f;
static bool g_has_target = false;
static bool g_stopped = true;
static volatile bool g_estop = false;
static volatile bool g_remote_lock = false;
static bool g_stall_event_latched = false;  // block rotctl motion; web UI still allowed
static int g_move_dir = 0;
static int g_move_speed = 50;
static int g_last_move_speed = 50;
static bool g_manual_el_cal_active = false;
static int g_manual_el_jog_dir = 0;
static bool g_pending_post_home = false;       // waiting for az reed home
static bool g_pending_after_el_home = false;  // waiting for el min home, then optional move
static float g_pending_post_home_el = 0.0f;
static bool g_az_unwind_pending = false;
static bool g_az_unwind_seen_run = false;
static bool g_az_limit_logged = false;
static bool g_prev_el_max = false;
static bool g_prev_az_min = false;
static bool g_prev_az_max = false;

static portMUX_TYPE g_cfg_mux = portMUX_INITIALIZER_UNLOCKED;
static float g_cfg_az_steps_per_deg = kAzStepsPerDegDefault;
static float g_cfg_el_steps_per_deg = kElStepsPerDegDefault;
static float g_cfg_az_north_offset_deg = kAzNorthOffsetDegDefault;
static float g_cfg_park_az_deg = kParkAzimuth;
static float g_cfg_park_el_deg = kParkElevation;
static float g_cfg_vmax_az = kMaxSpeedAzDegPerSecDefault;
static float g_cfg_vmax_el = kMaxSpeedElDegPerSecDefault;
static float g_cfg_accel_az = kAccelAzDegPerSec2Default;
static float g_cfg_accel_el = kAccelElDegPerSec2Default;
static float g_cfg_home_speed_az = kHomeSpeedAzDegPerSecDefault;
static float g_cfg_home_speed_el = kHomeSpeedElDegPerSecDefault;
static bool g_cfg_home_on_boot = kHomeOnBootDefault;
static bool g_cfg_rezero_on_00 = kRezeroOnZeroZeroDefault;
static bool g_cfg_az_dir_invert = kAzDirInvertDefault;
static bool g_cfg_el_dir_invert = kElDirInvertDefault;
static int g_cfg_sg_th_az = kStallGuardThAzDefault;
static int g_cfg_sg_th_el = kStallGuardThElDefault;
static uint16_t g_cfg_irun_az = kTmcRunCurrentMaDefault;
static uint16_t g_cfg_irun_el = kTmcRunCurrentMaDefault;
static uint16_t g_cfg_ihold_az = kTmcHoldCurrentMaDefault;
static uint16_t g_cfg_ihold_el = kTmcHoldCurrentMaDefault;
static bool g_cfg_spread_az = kTmcUseSpreadCycleDefault;
static bool g_cfg_spread_el = kTmcUseSpreadCycleDefault;
static uint8_t g_cfg_toff_az = kTmcToffDefault;
static uint8_t g_cfg_toff_el = kTmcToffDefault;
static uint8_t g_cfg_tbl_az = kTmcTblDefault;
static uint8_t g_cfg_tbl_el = kTmcTblDefault;
static uint8_t g_cfg_hstrt_az = kTmcHstrtDefault;
static uint8_t g_cfg_hstrt_el = kTmcHstrtDefault;
static uint8_t g_cfg_hend_az = kTmcHendDefault;
static uint8_t g_cfg_hend_el = kTmcHendDefault;
static bool g_cfg_idle_disable = kIdleDisableDriversDefault;
static float g_cfg_deadband_deg = kGotoDeadbandDegDefault;

static constexpr const char kPrefNamespace[] = "rotcfg";

static int32_t g_last_saved_az_steps = 0;
static int32_t g_last_saved_el_steps = 0;
static uint32_t g_last_pose_save_ms = 0;
static float g_prev_user_az_for_zero = 0.0f;
static uint32_t g_idle_disable_since_ms = 0;

static void persistCfgToPrefs();
static void pushMotionConfig();
static void applyTarget(float az, float el, bool allow_zero_rezero = true);
static bool startAzRezeroThenEl(float elDeg, const char* reason);
static bool startParkSequence();
static void cmdStopNoReply();
static void persistPoseNow();
static void maybeSavePose(bool forceZeroCross);
// Drop park/home/cal so a new goto or jog can take over immediately.
static void cancelHomeForNewCommand(const char* reason);

static float clampAz(float az) { return azClampUser(az, kAzUserMinDeg, kAzUserMaxDeg); }
static float clampEl(float el) { return elClampUser(el, kElUserMinDeg, kElUserMaxDeg); }

static float cfgDeadbandDeg() {
  portENTER_CRITICAL(&g_cfg_mux);
  float db = g_cfg_deadband_deg;
  portEXIT_CRITICAL(&g_cfg_mux);
  if (db < kGotoDeadbandDegMin) db = kGotoDeadbandDegMin;
  if (db > kGotoDeadbandDegMax) db = kGotoDeadbandDegMax;
  return db;
}

// Match limits_home elHomeSpeedDegS(): use home speed (and slow crawl near 0) for gotos to ~0°.
static float elGotoSpeedCapDegS(float target_el_deg) {
  if (target_el_deg > kElHomeSlowApproachDeg) return 0.0f;
  float home_el = kHomeSpeedElDegPerSecDefault;
  portENTER_CRITICAL(&g_cfg_mux);
  home_el = g_cfg_home_speed_el;
  portEXIT_CRITICAL(&g_cfg_mux);
  if (home_el < 0.1f) home_el = kHomeSpeedElDegPerSecDefault;
  const float cur = steppers::userElDeg();
  if (cur <= kElHomeSlowApproachDeg) {
    return fmaxf(0.1f, home_el * kHomeSlowSpeedScale);
  }
  return home_el;
}

static void loadCfgFromPrefs() {
  Preferences prefs;
  if (!prefs.begin(kPrefNamespace, true)) {
    logbuf::println("rotcfg: open failed (RO)");
    return;
  }
  g_cfg_az_steps_per_deg = prefs.getFloat("az_spd", kAzStepsPerDegDefault);
  g_cfg_el_steps_per_deg = prefs.getFloat("el_spd", kElStepsPerDegDefault);
  g_cfg_az_north_offset_deg = prefs.getFloat("az_north", kAzNorthOffsetDegDefault);
  g_cfg_park_az_deg = prefs.getFloat("park_az", kParkAzimuth);
  g_cfg_park_el_deg = prefs.getFloat("park_el", kParkElevation);
  g_cfg_vmax_az = prefs.getFloat("vmax_az", kMaxSpeedAzDegPerSecDefault);
  g_cfg_vmax_el = prefs.getFloat("vmax_el", kMaxSpeedElDegPerSecDefault);
  g_cfg_accel_az = prefs.getFloat("accel_az", kAccelAzDegPerSec2Default);
  g_cfg_accel_el = prefs.getFloat("accel_el", kAccelElDegPerSec2Default);
  g_cfg_home_speed_az = prefs.getFloat("home_vaz", kHomeSpeedAzDegPerSecDefault);
  g_cfg_home_speed_el = prefs.getFloat("home_vel", kHomeSpeedElDegPerSecDefault);
  g_cfg_home_on_boot = prefs.getBool("home_boot", kHomeOnBootDefault);
  g_cfg_rezero_on_00 = prefs.getBool("rezero_00", kRezeroOnZeroZeroDefault);
  g_cfg_az_dir_invert = prefs.getBool("az_dir_inv", kAzDirInvertDefault);
  g_cfg_el_dir_invert = prefs.getBool("el_dir_inv", kElDirInvertDefault);
  g_cfg_sg_th_az = prefs.getInt("sg_th_az", kStallGuardThAzDefault);
  g_cfg_sg_th_el = prefs.getInt("sg_th_el", kStallGuardThElDefault);
  {
    const uint16_t old_irun = static_cast<uint16_t>(prefs.getUInt("irun", kTmcRunCurrentMaDefault));
    const uint16_t old_ihold = static_cast<uint16_t>(prefs.getUInt("ihold", kTmcHoldCurrentMaDefault));
    g_cfg_irun_az = static_cast<uint16_t>(prefs.getUInt("irun_az", old_irun));
    g_cfg_irun_el = static_cast<uint16_t>(prefs.getUInt("irun_el", old_irun));
    g_cfg_ihold_az = static_cast<uint16_t>(prefs.getUInt("ihold_az", old_ihold));
    g_cfg_ihold_el = static_cast<uint16_t>(prefs.getUInt("ihold_el", old_ihold));
    const bool old_spread = prefs.getBool("spreadcyc", kTmcUseSpreadCycleDefault);
    g_cfg_spread_az = prefs.getBool("sprd_az", old_spread);
    g_cfg_spread_el = prefs.getBool("sprd_el", old_spread);
    auto loadToff = [&](const char* key, unsigned fallback) -> uint8_t {
      unsigned t = prefs.getUInt(key, fallback);
      if (t < kTmcToffMin) t = kTmcToffMin;
      if (t > kTmcToffMax) t = kTmcToffMax;
      return static_cast<uint8_t>(t);
    };
    auto loadTbl = [&](const char* key, unsigned fallback) -> uint8_t {
      unsigned t = prefs.getUInt(key, fallback);
      return (t == 16 || t == 24 || t == 36 || t == 54) ? static_cast<uint8_t>(t) : kTmcTblDefault;
    };
    auto loadHstrt = [&](const char* key, unsigned fallback) -> uint8_t {
      unsigned t = prefs.getUInt(key, fallback);
      return static_cast<uint8_t>(t > kTmcHstrtMax ? kTmcHstrtMax : t);
    };
    auto loadHend = [&](const char* key, unsigned fallback) -> uint8_t {
      unsigned t = prefs.getUInt(key, fallback);
      return static_cast<uint8_t>(t > kTmcHendMax ? kTmcHendMax : t);
    };
    const unsigned old_toff = prefs.getUInt("toff", kTmcToffDefault);
    const unsigned old_tbl = prefs.getUInt("tbl", kTmcTblDefault);
    const unsigned old_hstrt = prefs.getUInt("hstrt", kTmcHstrtDefault);
    const unsigned old_hend = prefs.getUInt("hend", kTmcHendDefault);
    g_cfg_toff_az = loadToff("toff_az", old_toff);
    g_cfg_toff_el = loadToff("toff_el", old_toff);
    g_cfg_tbl_az = loadTbl("tbl_az", old_tbl);
    g_cfg_tbl_el = loadTbl("tbl_el", old_tbl);
    g_cfg_hstrt_az = loadHstrt("hstrt_az", old_hstrt);
    g_cfg_hstrt_el = loadHstrt("hstrt_el", old_hstrt);
    g_cfg_hend_az = loadHend("hend_az", old_hend);
    g_cfg_hend_el = loadHend("hend_el", old_hend);
  }
  g_cfg_idle_disable = prefs.getBool("idle_dis", kIdleDisableDriversDefault);
  g_cfg_deadband_deg = prefs.getFloat("deadband", kGotoDeadbandDegDefault);
  if (g_cfg_deadband_deg < kGotoDeadbandDegMin) g_cfg_deadband_deg = kGotoDeadbandDegMin;
  if (g_cfg_deadband_deg > kGotoDeadbandDegMax) g_cfg_deadband_deg = kGotoDeadbandDegMax;
  const int32_t az_pos = prefs.getInt("az_pos", 0);
  const int32_t el_pos = prefs.getInt("el_pos", 0);
  g_remote_lock = prefs.getBool("rem_lock", false);
  prefs.end();

  steppers::setAzSteps(az_pos);
  steppers::setElSteps(el_pos);
  g_last_saved_az_steps = az_pos;
  g_last_saved_el_steps = el_pos;
  g_prev_user_az_for_zero = steppers::userAzDeg();
  home::setHomed(false);

  logbuf::printf("rotcfg: az_spd=%.2f el_spd=%.2f north=%.2f home_boot=%d az_pos=%ld el_pos=%ld rem_lock=%d\n",
                 static_cast<double>(g_cfg_az_steps_per_deg), static_cast<double>(g_cfg_el_steps_per_deg),
                 static_cast<double>(g_cfg_az_north_offset_deg), g_cfg_home_on_boot ? 1 : 0,
                 static_cast<long>(az_pos), static_cast<long>(el_pos), g_remote_lock ? 1 : 0);
}

static void persistCfgToPrefs() {
  Preferences prefs;
  if (!prefs.begin(kPrefNamespace, false)) return;
  prefs.putFloat("az_spd", g_cfg_az_steps_per_deg);
  prefs.putFloat("el_spd", g_cfg_el_steps_per_deg);
  prefs.putFloat("az_north", g_cfg_az_north_offset_deg);
  prefs.putFloat("park_az", g_cfg_park_az_deg);
  prefs.putFloat("park_el", g_cfg_park_el_deg);
  prefs.putFloat("vmax_az", g_cfg_vmax_az);
  prefs.putFloat("vmax_el", g_cfg_vmax_el);
  prefs.putFloat("accel_az", g_cfg_accel_az);
  prefs.putFloat("accel_el", g_cfg_accel_el);
  prefs.putFloat("home_vaz", g_cfg_home_speed_az);
  prefs.putFloat("home_vel", g_cfg_home_speed_el);
  prefs.putBool("home_boot", g_cfg_home_on_boot);
  prefs.putBool("rezero_00", g_cfg_rezero_on_00);
  prefs.putBool("az_dir_inv", g_cfg_az_dir_invert);
  prefs.putBool("el_dir_inv", g_cfg_el_dir_invert);
  prefs.putInt("sg_th_az", g_cfg_sg_th_az);
  prefs.putInt("sg_th_el", g_cfg_sg_th_el);
  prefs.putUInt("irun_az", g_cfg_irun_az);
  prefs.putUInt("irun_el", g_cfg_irun_el);
  prefs.putUInt("ihold_az", g_cfg_ihold_az);
  prefs.putUInt("ihold_el", g_cfg_ihold_el);
  prefs.putBool("sprd_az", g_cfg_spread_az);
  prefs.putBool("sprd_el", g_cfg_spread_el);
  prefs.putUInt("toff_az", g_cfg_toff_az);
  prefs.putUInt("toff_el", g_cfg_toff_el);
  prefs.putUInt("tbl_az", g_cfg_tbl_az);
  prefs.putUInt("tbl_el", g_cfg_tbl_el);
  prefs.putUInt("hstrt_az", g_cfg_hstrt_az);
  prefs.putUInt("hstrt_el", g_cfg_hstrt_el);
  prefs.putUInt("hend_az", g_cfg_hend_az);
  prefs.putUInt("hend_el", g_cfg_hend_el);
  prefs.putBool("idle_dis", g_cfg_idle_disable);
  prefs.putFloat("deadband", g_cfg_deadband_deg);
  prefs.end();
  delay(1);
}

static void persistPoseNow() {
  const int32_t az = steppers::azSteps();
  const int32_t el = steppers::elSteps();
  Preferences prefs;
  if (!prefs.begin(kPrefNamespace, false)) return;
  prefs.putInt("az_pos", az);
  prefs.putInt("el_pos", el);
  prefs.end();
  delay(1);
  g_last_saved_az_steps = az;
  g_last_saved_el_steps = el;
  g_last_pose_save_ms = millis();
}

static void maybeSavePose(bool forceZeroCross) {
  const int32_t az = steppers::azSteps();
  const int32_t el = steppers::elSteps();
  const bool changed = (az != g_last_saved_az_steps) || (el != g_last_saved_el_steps);
  if (forceZeroCross) {
    if (changed) persistPoseNow();
    return;
  }
  if ((millis() - g_last_pose_save_ms) < kAzPosSavePeriodMs) return;
  if (!changed) {
    g_last_pose_save_ms = millis();
    return;
  }
  persistPoseNow();
}

static void pushMotionConfig() {
  steppers::MotionConfig cfg;
  portENTER_CRITICAL(&g_cfg_mux);
  cfg.az_steps_per_deg = g_cfg_az_steps_per_deg;
  cfg.el_steps_per_deg = g_cfg_el_steps_per_deg;
  cfg.az_north_offset_deg = g_cfg_az_north_offset_deg;
  cfg.vmax_az_deg_s = g_cfg_vmax_az;
  cfg.vmax_el_deg_s = g_cfg_vmax_el;
  cfg.accel_az_deg_s2 = g_cfg_accel_az;
  cfg.accel_el_deg_s2 = g_cfg_accel_el;
  cfg.az_dir_invert = g_cfg_az_dir_invert;
  cfg.el_dir_invert = g_cfg_el_dir_invert;
  cfg.sg_th_az = g_cfg_sg_th_az;
  cfg.sg_th_el = g_cfg_sg_th_el;
  cfg.irun_ma_az = g_cfg_irun_az;
  cfg.irun_ma_el = g_cfg_irun_el;
  cfg.ihold_ma_az = g_cfg_ihold_az;
  cfg.ihold_ma_el = g_cfg_ihold_el;
  cfg.use_spreadcycle_az = g_cfg_spread_az;
  cfg.use_spreadcycle_el = g_cfg_spread_el;
  cfg.toff_az = g_cfg_toff_az;
  cfg.toff_el = g_cfg_toff_el;
  cfg.tbl_az = g_cfg_tbl_az;
  cfg.tbl_el = g_cfg_tbl_el;
  cfg.hstrt_az = g_cfg_hstrt_az;
  cfg.hstrt_el = g_cfg_hstrt_el;
  cfg.hend_az = g_cfg_hend_az;
  cfg.hend_el = g_cfg_hend_el;
  portEXIT_CRITICAL(&g_cfg_mux);
  steppers::applyConfig(cfg);
}

static void cancelHomeForNewCommand(const char* reason) {
  const bool was_home =
      home::busy() || g_pending_post_home || g_pending_after_el_home || g_manual_el_cal_active;
  if (!was_home) return;
  g_pending_post_home = false;
  g_pending_after_el_home = false;
  g_manual_el_cal_active = false;
  g_manual_el_jog_dir = 0;
  home::abort();
  logbuf::printf("home/park cancelled for %s\n", reason ? reason : "new command");
}

static void applyTarget(float az, float el, bool allow_zero_rezero) {
  if (g_estop) return;
  // Absolute gotos: 300° is the same heading as −60°. Fold into ±270 and move
  // linearly in the window (from +270 that is the long way left). Do not clamp
  // 300→270 and sit still, and do not drive past +270.
  const float az_in = az;
  az = azFoldToUserWindow(az, kAzUserMinDeg, kAzUserMaxDeg);
  el = clampEl(el);
  if (fabsf(az - az_in) > 0.05f) {
    logbuf::printf("target az folded %.2f → %.2f (stay in ±270)\n", static_cast<double>(az_in),
                   static_cast<double>(az));
  }

  bool want_rezero = false;
  if (allow_zero_rezero && fabsf(az) <= kAngleEpsilonDeg && fabsf(el) <= kAngleEpsilonDeg) {
    bool rezero_on_00 = false;
    portENTER_CRITICAL(&g_cfg_mux);
    rezero_on_00 = g_cfg_rezero_on_00;
    portEXIT_CRITICAL(&g_cfg_mux);
    want_rezero = rezero_on_00;
  }

  // Tracking apps often spam P 0 0 between passes — keep an in-progress 0,0 rezero.
  if (want_rezero && (g_pending_post_home || g_pending_after_el_home) &&
      fabsf(g_pending_post_home_el) <= kAngleEpsilonDeg) {
    return;
  }

  const float db = cfgDeadbandDeg();
  const float cur_az = steppers::userAzDeg();
  const float cur_el = steppers::userElDeg();
  // Already close enough: skip normal gotos. Do not skip an intentional 0,0 rezero —
  // that is how between-pass parking re-hits the reed/endstop after slip.
  if (!want_rezero && !home::busy() && !steppers::isRunning() &&
      fabsf(az - cur_az) <= db && fabsf(el - cur_el) <= db) {
    g_has_target = false;
    g_stopped = true;
    return;
  }

  if (want_rezero) {
    cancelHomeForNewCommand("goto");
    if (startAzRezeroThenEl(el, "goto 0,0")) return;
  }

  // Park/home fighting a satellite track was wrapping coax; new pose wins.
  cancelHomeForNewCommand("goto");

  g_target_az = az;
  g_target_el = el;
  g_has_target = true;
  g_stopped = false;
  g_move_dir = 0;
  steppers::clearStall();
  steppers::setDriversEnabled(true);
  steppers::moveToUser(az, el, elGotoSpeedCapDegS(el));
  logbuf::printf("target az=%.2f el=%.2f\n", static_cast<double>(az), static_cast<double>(el));
}

static bool startAzRezeroThenEl(float elDeg, const char* reason) {
  if (g_estop || home::busy()) return false;
  float home_speed_az = kHomeSpeedAzDegPerSecDefault;
  portENTER_CRITICAL(&g_cfg_mux);
  home_speed_az = g_cfg_home_speed_az;
  portEXIT_CRITICAL(&g_cfg_mux);

  g_has_target = false;
  g_move_dir = 0;
  g_manual_el_cal_active = false;
  g_manual_el_jog_dir = 0;
  g_pending_after_el_home = false;
  if (!home::startHomeAz(home_speed_az)) return false;
  g_pending_post_home = true;
  g_pending_post_home_el = clampEl(elDeg);
  g_stopped = false;
  logbuf::printf("%s: homing az reed, then el min endstop (final el=%.2f)\n",
                 reason ? reason : "rezero", static_cast<double>(g_pending_post_home_el));
  return true;
}

static bool startParkSequence() {
  float park_el = kParkElevation;
  portENTER_CRITICAL(&g_cfg_mux);
  park_el = g_cfg_park_el_deg;
  portEXIT_CRITICAL(&g_cfg_mux);
  return startAzRezeroThenEl(park_el, "park");
}

static void cmdStopNoReply() {
  g_stopped = true;
  g_has_target = false;
  g_move_dir = 0;
  g_move_speed = 0;
  g_pending_post_home = false;
  g_pending_after_el_home = false;
  g_az_unwind_pending = false;
  g_az_unwind_seen_run = false;
  home::abort();
  steppers::stop();
  // Flush software pose so a reboot cannot "forget" elevation (or a recent az move).
  persistPoseNow();
}

static bool startAzForceUnwind(int dirSign) {
  if (g_estop || home::busy() || steppers::isRunning() || g_az_unwind_pending) return false;

  const int sign = dirSign >= 0 ? 1 : -1;
  const float az_now = steppers::userAzDeg();
  const float az_after = az_now + static_cast<float>(sign) * kAzForceUnwindDeg;

  g_has_target = false;
  g_move_dir = 0;
  g_stopped = false;
  g_manual_el_cal_active = false;
  g_manual_el_jog_dir = 0;
  steppers::clearStall();
  steppers::setDriversEnabled(true);
  steppers::testJogRelative(true, sign, kAzForceUnwindDeg, true);
  g_az_unwind_seen_run = false;
  g_az_unwind_pending = true;
  logbuf::printf("force unwind: az %.2f → %.2f (motor + NVS follow)\n", static_cast<double>(az_now),
                 static_cast<double>(az_after));
  return true;
}

// Software-only wrap correction (no motor move). Always allowed so a 2-turn
// error (−720) can be walked back (−720 → −360 → 0). E-stop does not block this.
static bool startAzWrapShift(int dirSign) {
  if (home::busy() || steppers::isRunning() || g_az_unwind_pending) return false;

  const int sign = dirSign >= 0 ? 1 : -1;
  const float az_now = steppers::userAzDeg();
  const float az_after = az_now + static_cast<float>(sign) * kAzForceUnwindDeg;

  steppers::setUserAzDeg(az_after);
  persistPoseNow();
  g_prev_user_az_for_zero = steppers::userAzDeg();
  home::setHomed(false);
  logbuf::printf("az wrap shift: %.2f → %.2f (NVS saved, no move)\n", static_cast<double>(az_now),
                 static_cast<double>(az_after));
  return true;
}

static void engageEstop() {
  g_estop = true;
  cmdStopNoReply();
  steppers::setDriversEnHoldOff(false);  // e-stop must own ENN
  steppers::setDriversEnabled(false);
  events::add("WARN", "E-STOP engaged");
}

static void setRemoteLock(bool locked) {
  g_remote_lock = locked;
  Preferences prefs;
  if (prefs.begin(kPrefNamespace, false)) {
    prefs.putBool("rem_lock", locked);
    prefs.end();
  }
  if (locked) {
    // Stop any in-flight remote slew so local UI can take over cleanly.
    cmdStopNoReply();
    events::add("INFO", "remote lock ON (rotctl motion blocked)");
  } else {
    events::add("INFO", "remote lock OFF (rotctl motion allowed)");
  }
}

// True for rotctl commands that would move or park the rotator.
static bool isRotctlMotionCommand(char sc, const String& longName) {
  if (sc == '\\') {
    return longName == "set_pos" || longName == "move" || longName == "park";
  }
  return sc == 'P' || sc == 'M' || sc == 'K';
}

static bool g_wifi_connected = false;
static bool g_ota_started = false;
static uint32_t g_wifi_next_attempt_ms = 0;

static void setupOta() {
  if (g_ota_started) return;
  if (strlen(OTA_PASSWORD) == 0) {
    logbuf::println("OTA disabled: OTA_PASSWORD is empty");
    g_ota_started = true;
    return;
  }

  ArduinoOTA.setHostname(OTA_HOSTNAME);
  ArduinoOTA.setPassword(OTA_PASSWORD);

  ArduinoOTA.onStart([]() {
    // Never allow an OTA flash while either axis can move.
    engageEstop();
    const char* type = (ArduinoOTA.getCommand() == U_FLASH) ? "firmware" : "filesystem";
    logbuf::printf("OTA start: %s\n", type);
  });
  ArduinoOTA.onEnd([]() { logbuf::println("OTA complete; rebooting"); });
  ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
    static unsigned int last_percent = 101;
    const unsigned int percent = total ? (progress * 100U) / total : 0U;
    if (percent != last_percent && (percent % 10U == 0U || percent == 100U)) {
      last_percent = percent;
      logbuf::printf("OTA progress: %u%%\n", percent);
    }
  });
  ArduinoOTA.onError([](ota_error_t error) {
    const char* reason = "unknown";
    switch (error) {
      case OTA_AUTH_ERROR:
        reason = "auth";
        break;
      case OTA_BEGIN_ERROR:
        reason = "begin";
        break;
      case OTA_CONNECT_ERROR:
        reason = "connect";
        break;
      case OTA_RECEIVE_ERROR:
        reason = "receive";
        break;
      case OTA_END_ERROR:
        reason = "end";
        break;
    }
    logbuf::printf("OTA error %u: %s\n", static_cast<unsigned>(error), reason);
    events::addf("ERROR", "ArduinoOTA failed: %s", reason);
  });

  ArduinoOTA.begin();
  g_ota_started = true;
  logbuf::printf("OTA ready: %s.local (password protected)\n", OTA_HOSTNAME);
}

static void onWifiConnected() {
  g_wifi_connected = true;
  logbuf::printf("wifi ok ip=%s rssi=%d\n", WiFi.localIP().toString().c_str(), WiFi.RSSI());
  events::startNtp();
  setupOta();
}

static void maintainWifi() {
  const wl_status_t st = WiFi.status();
  if (st == WL_CONNECTED) {
    if (!g_wifi_connected) onWifiConnected();
    return;
  }

  if (g_wifi_connected) {
    g_wifi_connected = false;
    logbuf::printf("wifi lost status=%d — will reconnect\n", static_cast<int>(st));
    g_wifi_next_attempt_ms = 0;
  }

  const uint32_t now = millis();
  if (static_cast<int32_t>(now - g_wifi_next_attempt_ms) < 0) return;
  g_wifi_next_attempt_ms = now + kWifiReconnectIntervalMs;
  logbuf::printf("wifi reconnecting ssid=%s\n", WIFI_SSID);
  WiFi.disconnect();
  WiFi.begin(WIFI_SSID, WIFI_PASS);
}

static void controlTask(void* /*param*/) {
  for (;;) {
    // Sample switches once per tick; home::tick() must not re-sample (would clear edges).
    limits::sampleEdges();

    // El max / az ±270 are not header lights; log once when first reached.
    // Check el-max before home::tick() so cal's CalElToMax phase is still current.
    {
      const bool el_max = limits::elMaxActive();
      const bool cal_seeking_el_max = (home::phase() == home::Phase::CalElToMax);
      const bool manual_seeking_el_max = g_manual_el_cal_active && g_manual_el_jog_dir > 0;
      if (el_max && !g_prev_el_max && !cal_seeking_el_max && !manual_seeking_el_max) {
        events::addf("WARN", "el max endstop hit el=%.2f",
                     static_cast<double>(steppers::userElDeg()));
      }
      g_prev_el_max = el_max;

      const bool az_min = steppers::azAtMin();
      const bool az_max = steppers::azAtMax();
      if (!g_az_unwind_pending) {
        if (az_min && !g_prev_az_min) {
          events::addf("WARN", "az travel limit hit -270 az=%.2f",
                       static_cast<double>(steppers::userAzDeg()));
        }
        if (az_max && !g_prev_az_max) {
          events::addf("WARN", "az travel limit hit +270 az=%.2f",
                       static_cast<double>(steppers::userAzDeg()));
        }
      }
      g_prev_az_min = az_min;
      g_prev_az_max = az_max;
    }

    home::tick();

    if (home::azHomeComplete()) {
      // The reed establishes the mechanical zero; save it immediately so a
      // restart cannot restore the pre-home azimuth.
      persistPoseNow();
      home::clearAzHomeComplete();
      if (g_pending_post_home) {
        g_pending_post_home = false;
        float home_speed_el;
        portENTER_CRITICAL(&g_cfg_mux);
        home_speed_el = g_cfg_home_speed_el;
        portEXIT_CRITICAL(&g_cfg_mux);
        if (!home::startHomeEl(home_speed_el)) {
          g_stopped = true;
          logbuf::println("rezero: elevation home failed to start");
        } else {
          g_pending_after_el_home = true;
          logbuf::println("rezero: azimuth at reed; seeking elevation min endstop");
        }
      }
    }
    if (home::elHomeComplete()) {
      home::clearElHomeComplete();
      if (g_pending_after_el_home) {
        g_pending_after_el_home = false;
        // True 0°: min endstop is active. Only move again if park/final el is above zero.
        if (fabsf(g_pending_post_home_el) > kAngleEpsilonDeg) {
          applyTarget(steppers::userAzDeg(), g_pending_post_home_el, false);
          logbuf::printf("rezero: elevation zeroed at min endstop; moving to el=%.2f\n",
                         static_cast<double>(g_pending_post_home_el));
        } else {
          g_stopped = true;
          logbuf::println("rezero complete: az at reed, el at min endstop (0 deg)");
        }
      }
    }
    if ((g_pending_post_home || g_pending_after_el_home) && home::phase() == home::Phase::Error) {
      g_pending_post_home = false;
      g_pending_after_el_home = false;
      g_stopped = true;
      logbuf::println("rezero aborted because home failed");
      events::addf("ERROR", "rezero aborted: %s", home::lastError());
    }

    {
      static home::Phase s_prev_home_phase = home::Phase::Idle;
      const home::Phase hp = home::phase();
      if (hp == home::Phase::Error && s_prev_home_phase != home::Phase::Error) {
        events::addf("ERROR", "home/cal failed: %s", home::lastError());
      }
      s_prev_home_phase = hp;
    }

    if (home::calAzComplete()) {
      const float steps_per_deg = home::lastCalAzStepsPerDeg();
      portENTER_CRITICAL(&g_cfg_mux);
      g_cfg_az_steps_per_deg = steps_per_deg;
      portEXIT_CRITICAL(&g_cfg_mux);
      home::clearCalFlags();
      pushMotionConfig();
      persistCfgToPrefs();
      logbuf::printf("cal az: applied %.3f steps/deg\n", static_cast<double>(steps_per_deg));
    }
    if (home::calElComplete()) {
      portENTER_CRITICAL(&g_cfg_mux);
      g_cfg_el_steps_per_deg = home::lastCalElStepsPerDeg();
      portEXIT_CRITICAL(&g_cfg_mux);
      home::clearCalFlags();
      pushMotionConfig();
      persistCfgToPrefs();
    }

    if (g_estop) {
      steppers::setDriversEnabled(false);
      vTaskDelay(pdMS_TO_TICKS(kControlPeriodMs));
      continue;
    }

    if (limits::elMaxActive()) {
      const float el = steppers::userElDeg();
      const home::Phase home_phase = home::phase();
      const bool homing_down =
          home::busy() && (home_phase == home::Phase::ElSeekMin || home_phase == home::Phase::CalElSeekMin);
      const bool jogging_down =
          (g_move_dir & (kMoveDown | kMoveDownLeft | kMoveDownRight)) != 0;
      const bool targeting_down = g_has_target && g_target_el < el;
      const bool manual_cal_down = g_manual_el_cal_active && g_manual_el_jog_dir < 0;
      // The upper switch blocks upward motion, but must allow moving down away from it.
      if (steppers::elRunning() && !homing_down && !jogging_down && !targeting_down && !manual_cal_down) {
        steppers::forceStopOnElMax();
        if (g_has_target) {
          g_has_target = false;
          g_stopped = true;
          logbuf::println("el max hit — stopped");
        }
      }
    }

    if (limits::elMinActive()) {
      const float el = steppers::userElDeg();
      const home::Phase home_phase = home::phase();
      const bool homing_down =
          home::busy() && (home_phase == home::Phase::ElSeekMin || home_phase == home::Phase::CalElSeekMin);
      const bool jogging_down =
          (g_move_dir & (kMoveDown | kMoveDownLeft | kMoveDownRight)) != 0;
      const bool targeting_down = g_has_target && g_target_el < el;
      const bool manual_cal_down = g_manual_el_cal_active && g_manual_el_jog_dir < 0;
      if (steppers::elRunning() && (homing_down || jogging_down || targeting_down || manual_cal_down)) {
        steppers::forceStopOnElMin();
        steppers::setElSteps(0);
        if (g_manual_el_cal_active && manual_cal_down) {
          g_manual_el_jog_dir = 0;
          logbuf::println("manual el cal: min endstop reached; reset to 0 deg");
        } else if (g_has_target && g_target_el <= kElHomeSlowApproachDeg) {
          g_has_target = false;
          g_stopped = true;
          logbuf::println("el min endstop hit — stopped at 0 deg");
        } else if (targeting_down || jogging_down) {
          logbuf::println("el min endstop hit — stopped");
        }
      } else if (steppers::userElDeg() < -0.5f) {
        steppers::setElSteps(0);
      }
    }

    // Software az travel window (−270…+270). Force-unwind is the only exception.
    if (!g_az_unwind_pending) {
      const bool at_min = steppers::azAtMin();
      const bool at_max = steppers::azAtMax();
      const bool out_left = at_min && steppers::azMovingLeft();
      const bool out_right = at_max && steppers::azMovingRight();
      if (out_left || out_right) {
        steppers::forceStopAz();
        if (g_has_target) {
          g_has_target = false;
          g_stopped = true;
        }
        if (out_left) g_move_dir &= ~(kMoveLeft | kMoveUpLeft | kMoveDownLeft);
        if (out_right) g_move_dir &= ~(kMoveRight | kMoveUpRight | kMoveDownRight);
        if (g_move_dir == 0) g_stopped = true;
        if (!g_az_limit_logged) {
          g_az_limit_logged = true;
          logbuf::printf("az travel limit: stopped at %.2f (%s)\n",
                         static_cast<double>(steppers::userAzDeg()), out_left ? "min" : "max");
        }
      } else if (!at_min && !at_max) {
        g_az_limit_logged = false;
      }
    }

    // StallGuard is ignored during home/cal: at home speeds SG_RESULT is often
    // near zero even unloaded, so any SGTHRS>0 false-trips and used to either
    // creep (restart) or abort every attempt. Reed / el endstops cover homing.
    if (!home::busy()) {
      steppers::pollStall();
      if (g_manual_el_jog_dir != 0 && !steppers::elRunning()) g_manual_el_jog_dir = 0;
      if (!steppers::stalled()) {
        g_stall_event_latched = false;
      } else {
        g_has_target = false;
        g_move_dir = 0;
        g_stopped = true;
        if (!g_stall_event_latched) {
          g_stall_event_latched = true;
          events::addf("WARN", "motor stall az=%d el=%d", steppers::azStalled() ? 1 : 0,
                       steppers::elStalled() ? 1 : 0);
        }
        if (g_az_unwind_pending) {
          g_az_unwind_pending = false;
          g_az_unwind_seen_run = false;
          persistPoseNow();
          g_prev_user_az_for_zero = steppers::userAzDeg();
          logbuf::printf("force unwind aborted (stall) — az left at %.2f\n",
                         static_cast<double>(steppers::userAzDeg()));
          events::addf("WARN", "force unwind aborted (stall) az=%.2f",
                       static_cast<double>(steppers::userAzDeg()));
        }
      }
    } else if (g_manual_el_jog_dir != 0 && !steppers::elRunning()) {
      g_manual_el_jog_dir = 0;
    }

    if (g_az_unwind_pending) {
      if (!g_az_unwind_seen_run) {
        if (steppers::azRunning()) g_az_unwind_seen_run = true;
      } else if (!steppers::azRunning()) {
        // Keep software az synced to the motor (±360); may be outside ±270 after recovery.
        persistPoseNow();
        g_az_unwind_pending = false;
        g_az_unwind_seen_run = false;
        g_stopped = true;
        g_prev_user_az_for_zero = steppers::userAzDeg();
        logbuf::printf("force unwind complete: az now %.2f (NVS saved)\n",
                       static_cast<double>(steppers::userAzDeg()));
      }
    }

    if (!home::busy()) {
      if (g_move_dir != 0) {
        float scale = static_cast<float>(g_move_speed) / 100.0f;
        if (scale < 0.05f) scale = 0.05f;
        int dir = g_move_dir;
        if (dir & kMoveDown && limits::elMinActive()) {
          dir &= ~(kMoveDown | kMoveDownLeft | kMoveDownRight);
        }
        if (dir & kMoveUp && limits::elMaxActive()) {
          dir &= ~(kMoveUp | kMoveUpLeft | kMoveUpRight);
        }
        if ((dir & (kMoveLeft | kMoveUpLeft | kMoveDownLeft)) && steppers::azAtMin()) {
          dir &= ~(kMoveLeft | kMoveUpLeft | kMoveDownLeft);
        }
        if ((dir & (kMoveRight | kMoveUpRight | kMoveDownRight)) && steppers::azAtMax()) {
          dir &= ~(kMoveRight | kMoveUpRight | kMoveDownRight);
        }
        if (dir == 0) {
          steppers::stop();
        } else {
          steppers::startJog(dir, scale);
        }
      } else if (g_has_target) {
        const float az = steppers::userAzDeg();
        const float el = steppers::userElDeg();
        const float db = cfgDeadbandDeg();
        if (!steppers::isRunning() && fabsf(az - g_target_az) <= db && fabsf(el - g_target_el) <= db) {
          g_has_target = false;
          g_stopped = true;
        } else if (!steppers::isRunning()) {
          // Re-issue if stopped short / interrupted.
          steppers::moveToUser(g_target_az, g_target_el, elGotoSpeedCapDegS(g_target_el));
        }
      }
    }

    const float azNow = steppers::userAzDeg();
    if (azCrossesZero(g_prev_user_az_for_zero, azNow)) {
      maybeSavePose(true);
    }
    g_prev_user_az_for_zero = azNow;
    maybeSavePose(false);

    bool idle_disable = false;
    portENTER_CRITICAL(&g_cfg_mux);
    idle_disable = g_cfg_idle_disable;
    portEXIT_CRITICAL(&g_cfg_mux);
    const bool keep_coils_on =
        home::busy() || g_pending_post_home || g_pending_after_el_home || g_manual_el_cal_active ||
        g_az_unwind_pending || g_move_dir != 0 || g_has_target || steppers::isRunning();
    if (idle_disable && !keep_coils_on) {
      if (g_idle_disable_since_ms == 0) g_idle_disable_since_ms = millis();
      if (steppers::driversEnabled() &&
          (millis() - g_idle_disable_since_ms) >= kIdleDisableDelayMs) {
        steppers::setDriversEnabled(false);
      }
    } else {
      g_idle_disable_since_ms = 0;
    }

    vTaskDelay(pdMS_TO_TICKS(kControlPeriodMs));
  }
}

static void sendRprt(WiFiClient& client, int code) { client.printf("RPRT %d\n", code); }

static void fixCommaDecimals(String& s) { s.replace(',', '.'); }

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
  client.print("1\n");
  client.printf("%d\n", kHamlibDumpStateModel);
  client.printf("min_az=%lf\n", kDumpStateMinAz);
  client.printf("max_az=%lf\n", kDumpStateMaxAz);
  client.printf("min_el=%lf\n", static_cast<double>(kRotctlHamlibElMinDeg));
  client.printf("max_el=%lf\n", static_cast<double>(kRotctlHamlibElMaxDeg));
  client.print("south_zero=0\n");
  client.print("rot_type=AzEl\n");
  client.print("done\n");
}

static void cmdStop(WiFiClient& client) {
  cmdStopNoReply();
  sendRprt(client, kRigOk);
}

static void handleLine(WiFiClient& client, const String& lineIn) {
  String line = lineIn;
  line.trim();
  if (line.length() == 0) return;
  while (line.length() > 0 && line[0] == '+') {
    line = line.substring(1);
    line.trim();
  }
  if (line.length() == 0) return;
  if (line[0] == '#') return;

  // get_pos is polled constantly; keep P / set_pos in the web UI log.
  String cmd = line;
  cmd.toLowerCase();
  const bool is_get_pos = (line == "p") || (cmd == "\\get_pos") || cmd.startsWith("\\get_pos ");
  if (!is_get_pos) {
    logbuf::printf("rotctl: %s\n", line.c_str());
  }

  if (g_estop) {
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

    if (g_remote_lock && isRotctlMotionCommand(sc, name)) {
      sendRprt(client, kRigEnavail);
      return;
    }

    if (name == "set_pos") {
      float az, el;
      if (!parseTwoFloats(rest, az, el)) {
        sendRprt(client, kRigEinval);
        return;
      }
      applyTarget(az, el);
      sendRprt(client, kRigOk);
      return;
    }
    if (name == "get_pos") {
      client.printf("%.2f\n%.2f\n", static_cast<double>(steppers::userAzDeg()),
                    static_cast<double>(steppers::userElDeg()));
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
      cancelHomeForNewCommand("move");
      g_has_target = false;
      g_stopped = false;
      g_move_dir = dir;
      g_move_speed = use_spd;
      steppers::clearStall();
      steppers::setDriversEnabled(true);
      sendRprt(client, kRigOk);
      return;
    }
    if (name == "park") {
      sendRprt(client, startParkSequence() ? kRigOk : kRigEnavail);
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
    if (name == "get_info") {
      client.printf("%s\n", kRotctlGetInfoModel);
      return;
    }
    sendRprt(client, kRigEnavail);
    return;
  }

  if (g_remote_lock && isRotctlMotionCommand(sc, String())) {
    sendRprt(client, kRigEnavail);
    return;
  }

  switch (sc) {
    case 'P': {
      String args = line.substring(1);
      args.trim();
      float az, el;
      if (!parseTwoFloats(args, az, el)) {
        sendRprt(client, kRigEinval);
        return;
      }
      applyTarget(az, el);
      sendRprt(client, kRigOk);
      break;
    }
    case 'p': {
      client.printf("%.2f\n%.2f\n", static_cast<double>(steppers::userAzDeg()),
                    static_cast<double>(steppers::userElDeg()));
      break;
    }
    case 'S':
      cmdStop(client);
      break;
    case 'M': {
      String args = line.substring(1);
      args.trim();
      int dir, speed;
      if (!parseMoveArgs(args, dir, speed)) {
        sendRprt(client, kRigEinval);
        return;
      }
      if (speed >= 0) g_last_move_speed = speed;
      const int use_spd = (speed < 0) ? g_last_move_speed : speed;
      cancelHomeForNewCommand("move");
      g_has_target = false;
      g_stopped = false;
      g_move_dir = dir;
      g_move_speed = use_spd;
      steppers::clearStall();
      steppers::setDriversEnabled(true);
      sendRprt(client, kRigOk);
      break;
    }
    case 'K':
      sendRprt(client, startParkSequence() ? kRigOk : kRigEnavail);
      break;
    case '_':
      client.printf("%s\n", kRotctlGetInfoModel);
      break;
    default:
      sendRprt(client, kRigEnimpl);
      break;
  }
}

static void tcpTask(void* /*param*/) {
  WiFiServer server(kRotctldPort);
  server.begin();
  server.setNoDelay(true);
  logbuf::printf("rotctl listening on %u\n", static_cast<unsigned>(kRotctldPort));
  for (;;) {
    WiFiClient client = server.available();
    if (client) {
      client.setTimeout(50);
      String line;
      while (client.connected()) {
        while (client.available()) {
          char c = static_cast<char>(client.read());
          if (c == '\n') {
            handleLine(client, line);
            line = "";
          } else if (c != '\r') {
            if (line.length() < 200) line += c;
          }
        }
        delay(1);
      }
      client.stop();
    }
    delay(2);
  }
}

// Stream::readStringUntil busy-waits up to client.getTimeout() per character with
// no yield. That starves IDLE0 (watched by the task WDT) when the UI piles up
// connections or WiFi is lossy. Read with delay(1) instead.
static constexpr uint32_t kHttpHeaderTimeoutMs = 400;
static constexpr size_t kHttpMaxLine = 512;
static constexpr size_t kHttpWriteChunk = 256;

static void httpWriteRaw(WiFiClient& client, const char* data, size_t len) {
  size_t off = 0;
  uint32_t stall_ms = millis();
  while (off < len && client.connected()) {
    size_t n = len - off;
    if (n > kHttpWriteChunk) n = kHttpWriteChunk;
    const size_t w = client.write(reinterpret_cast<const uint8_t*>(data + off), n);
    if (w == 0) {
      if (millis() - stall_ms > 1500) break;
      delay(1);
      continue;
    }
    stall_ms = millis();
    off += w;
    delay(0);
  }
}

static bool httpReadLineYielding(WiFiClient& client, String& out, uint32_t deadline_ms) {
  out = "";
  while (static_cast<int32_t>(deadline_ms - millis()) > 0 && client.connected()) {
    if (!client.available()) {
      delay(1);
      continue;
    }
    while (client.available()) {
      if (static_cast<int32_t>(deadline_ms - millis()) <= 0) return false;
      const int c = client.read();
      if (c < 0) break;
      if (c == '\n') {
        if (out.endsWith("\r")) out.remove(out.length() - 1);
        return true;
      }
      if (out.length() < kHttpMaxLine) out += static_cast<char>(c);
    }
  }
  return false;
}

static void httpWriteSimple(WiFiClient& client, const char* status, const char* ctype, const char* body) {
  const size_t len = strlen(body);
  client.printf("HTTP/1.1 %s\r\n", status);
  client.print("Connection: close\r\n");
  client.printf("Content-Type: %s\r\n", ctype);
  client.printf("Content-Length: %u\r\n", static_cast<unsigned>(len));
  client.print("\r\n");
  httpWriteRaw(client, body, len);
}

static void httpWriteProgmem(WiFiClient& client, const char* status, const char* ctype, const char* html) {
  const size_t len = strlen(html);
  client.printf("HTTP/1.1 %s\r\n", status);
  client.print("Connection: close\r\n");
  client.printf("Content-Type: %s\r\n", ctype);
  client.printf("Content-Length: %u\r\n", static_cast<unsigned>(len));
  client.print("\r\n");
  httpWriteRaw(client, html, len);
}

static void httpWriteBinary(WiFiClient& client, const char* status, const char* ctype, const uint8_t* data,
                            size_t len) {
  client.printf("HTTP/1.1 %s\r\n", status);
  client.print("Connection: close\r\n");
  client.printf("Content-Type: %s\r\n", ctype);
  client.print("Cache-Control: public, max-age=86400\r\n");
  client.printf("Content-Length: %u\r\n", static_cast<unsigned>(len));
  client.print("\r\n");
  httpWriteRaw(client, reinterpret_cast<const char*>(data), len);
}

static bool jsonKeyPresent(const String& body, const char* key) { return body.indexOf(key) >= 0; }

static bool parseJsonNumber(const String& body, const char* key, float& out) {
  int k = body.indexOf(key);
  if (k < 0) return false;
  int c = body.indexOf(':', k);
  if (c < 0) return false;
  int i = c + 1;
  while (i < (int)body.length() && std::isspace(static_cast<unsigned char>(body[i]))) i++;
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

static bool parseJsonColonNumber(const String& body, const char* keyWithColon, float& out) {
  int k = body.indexOf(keyWithColon);
  if (k < 0) return false;
  int i = k + static_cast<int>(strlen(keyWithColon));
  while (i < (int)body.length() && std::isspace(static_cast<unsigned char>(body[i]))) i++;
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
  const uint32_t deadline = millis() + 50;
  while (client.connected() && millis() < deadline) {
    while (client.available()) body += static_cast<char>(client.read());
    if (!client.available()) delay(1);
  }
  return body;
}

static void fillStatusJson(char* buf, size_t cap) {
  float paz, pel, vmax_az, vmax_el, accel_az, accel_el, home_az, home_el, north, az_spd, el_spd, deadband;
  bool home_boot, rezero_00, az_inv, el_inv, idle_disable;
  int sg_az, sg_el;
  uint16_t irun_az, irun_el, ihold_az, ihold_el;
  uint8_t toff_az, toff_el, tbl_az, tbl_el, hstrt_az, hstrt_el, hend_az, hend_el;
  bool spread_az, spread_el;
  portENTER_CRITICAL(&g_cfg_mux);
  paz = g_cfg_park_az_deg;
  pel = g_cfg_park_el_deg;
  vmax_az = g_cfg_vmax_az;
  vmax_el = g_cfg_vmax_el;
  accel_az = g_cfg_accel_az;
  accel_el = g_cfg_accel_el;
  home_az = g_cfg_home_speed_az;
  home_el = g_cfg_home_speed_el;
  north = g_cfg_az_north_offset_deg;
  az_spd = g_cfg_az_steps_per_deg;
  el_spd = g_cfg_el_steps_per_deg;
  home_boot = g_cfg_home_on_boot;
  rezero_00 = g_cfg_rezero_on_00;
  idle_disable = g_cfg_idle_disable;
  az_inv = g_cfg_az_dir_invert;
  el_inv = g_cfg_el_dir_invert;
  sg_az = g_cfg_sg_th_az;
  sg_el = g_cfg_sg_th_el;
  irun_az = g_cfg_irun_az;
  irun_el = g_cfg_irun_el;
  ihold_az = g_cfg_ihold_az;
  ihold_el = g_cfg_ihold_el;
  spread_az = g_cfg_spread_az;
  spread_el = g_cfg_spread_el;
  toff_az = g_cfg_toff_az;
  toff_el = g_cfg_toff_el;
  tbl_az = g_cfg_tbl_az;
  tbl_el = g_cfg_tbl_el;
  hstrt_az = g_cfg_hstrt_az;
  hstrt_el = g_cfg_hstrt_el;
  hend_az = g_cfg_hend_az;
  hend_el = g_cfg_hend_el;
  deadband = g_cfg_deadband_deg;
  portEXIT_CRITICAL(&g_cfg_mux);
  const steppers::DriverCommunication az_comm = steppers::azCommunication();
  const steppers::DriverCommunication el_comm = steppers::elCommunication();

  snprintf(
      buf, cap,
      "{\"ok\":true,\"az\":%.3f,\"el\":%.3f,\"target_az\":%.3f,\"target_el\":%.3f,\"has_target\":%s,"
      "\"stopped\":%s,\"estop\":%s,\"remote_lock\":%s,\"homed\":%s,\"home_on_boot\":%s,\"rezero_on_00\":%s,\"idle_disable_drivers\":%s,"
      "\"drivers_enabled\":%s,\"drivers_en_hold_off\":%s,\"home_phase\":\"%s\","
      "\"home_error\":\"%s\",\"running\":%s,\"stalled\":%s,\"az_stalled\":%s,\"el_stalled\":%s,"
      "\"reed\":%s,\"el_min\":%s,\"el_max\":%s,\"az_at_min\":%s,\"az_at_max\":%s,"
      "\"park_az_deg\":%.2f,\"park_el_deg\":%.2f,"
      "\"az_steps_per_deg\":%.3f,\"el_steps_per_deg\":%.3f,\"az_north_offset_deg\":%.2f,"
      "\"vmax_az\":%.2f,\"vmax_el\":%.2f,\"accel_az\":%.2f,\"accel_el\":%.2f,"
      "\"home_speed_az\":%.2f,\"home_speed_el\":%.2f,\"deadband_deg\":%.2f,"
      "\"az_dir_invert\":%s,\"el_dir_invert\":%s,\"sg_th_az\":%d,\"sg_th_el\":%d,"
      "\"irun_ma_az\":%u,\"irun_ma_el\":%u,\"ihold_ma_az\":%u,\"ihold_ma_el\":%u,"
      "\"use_spreadcycle_az\":%s,\"use_spreadcycle_el\":%s,"
      "\"toff_az\":%u,\"toff_el\":%u,\"tbl_az\":%u,\"tbl_el\":%u,"
      "\"hstrt_az\":%u,\"hstrt_el\":%u,\"hend_az\":%u,\"hend_el\":%u,"
      "\"az_steps\":%ld,\"el_steps\":%ld,"
      "\"tmc_az_ok\":%s,\"tmc_az_status\":\"%s\",\"tmc_az_code\":%u,\"tmc_az_version\":%u,\"tmc_az_ifcnt\":%u,"
      "\"tmc_el_ok\":%s,\"tmc_el_status\":\"%s\",\"tmc_el_code\":%u,\"tmc_el_version\":%u,\"tmc_el_ifcnt\":%u}\n",
      static_cast<double>(steppers::userAzDeg()), static_cast<double>(steppers::userElDeg()),
      static_cast<double>(g_target_az), static_cast<double>(g_target_el), g_has_target ? "true" : "false",
      g_stopped ? "true" : "false", g_estop ? "true" : "false", g_remote_lock ? "true" : "false",
      home::isHomed() ? "true" : "false",
      home_boot ? "true" : "false", rezero_00 ? "true" : "false", idle_disable ? "true" : "false",
      steppers::driversEnabled() ? "true" : "false", steppers::driversEnHoldOff() ? "true" : "false",
      home::phaseName(), home::lastError(),
      steppers::isRunning() ? "true" : "false", steppers::stalled() ? "true" : "false",
      steppers::azStalled() ? "true" : "false", steppers::elStalled() ? "true" : "false",
      limits::reedActive() ? "true" : "false", limits::elMinActive() ? "true" : "false",
      limits::elMaxActive() ? "true" : "false", steppers::azAtMin() ? "true" : "false",
      steppers::azAtMax() ? "true" : "false", static_cast<double>(paz), static_cast<double>(pel),
      static_cast<double>(az_spd), static_cast<double>(el_spd), static_cast<double>(north),
      static_cast<double>(vmax_az), static_cast<double>(vmax_el), static_cast<double>(accel_az),
      static_cast<double>(accel_el), static_cast<double>(home_az), static_cast<double>(home_el),
      static_cast<double>(deadband),
      az_inv ? "true" : "false", el_inv ? "true" : "false", sg_az, sg_el,
      static_cast<unsigned>(irun_az), static_cast<unsigned>(irun_el),
      static_cast<unsigned>(ihold_az), static_cast<unsigned>(ihold_el),
      spread_az ? "true" : "false", spread_el ? "true" : "false",
      static_cast<unsigned>(toff_az), static_cast<unsigned>(toff_el),
      static_cast<unsigned>(tbl_az), static_cast<unsigned>(tbl_el),
      static_cast<unsigned>(hstrt_az), static_cast<unsigned>(hstrt_el),
      static_cast<unsigned>(hend_az), static_cast<unsigned>(hend_el),
      static_cast<long>(steppers::azSteps()),
      static_cast<long>(steppers::elSteps()), az_comm.ok ? "true" : "false",
      steppers::communicationText(az_comm.test_code), static_cast<unsigned>(az_comm.test_code),
      static_cast<unsigned>(az_comm.version), static_cast<unsigned>(az_comm.ifcnt),
      el_comm.ok ? "true" : "false", steppers::communicationText(el_comm.test_code),
      static_cast<unsigned>(el_comm.test_code), static_cast<unsigned>(el_comm.version),
      static_cast<unsigned>(el_comm.ifcnt));
}

static bool otaPasswordMatches(const String& supplied) {
  const size_t expected_len = strlen(OTA_PASSWORD);
  if (supplied.length() != expected_len || expected_len == 0) return false;
  uint8_t diff = 0;
  for (size_t i = 0; i < expected_len; ++i) {
    diff |= static_cast<uint8_t>(supplied[i] ^ OTA_PASSWORD[i]);
  }
  return diff == 0;
}

static void httpHandleFirmwareUpload(WiFiClient& client, int contentLength) {
  if (contentLength <= 0) {
    httpWriteSimple(client, "411 Length Required", "application/json; charset=utf-8",
                    "{\"ok\":false,\"error\":\"missing_firmware_length\"}\n");
    return;
  }

  engageEstop();
  logbuf::printf("web OTA start: %d bytes\n", contentLength);

  if (!Update.begin(static_cast<size_t>(contentLength), U_FLASH)) {
    logbuf::printf("web OTA begin failed: error=%u\n", static_cast<unsigned>(Update.getError()));
    events::addf("ERROR", "web OTA begin failed: error=%u", static_cast<unsigned>(Update.getError()));
    httpWriteSimple(client, "507 Insufficient Storage", "application/json; charset=utf-8",
                    "{\"ok\":false,\"error\":\"update_begin_failed\"}\n");
    return;
  }

  uint8_t chunk[1024];
  int remaining = contentLength;
  uint32_t last_data_ms = millis();
  int last_logged_percent = -1;
  bool write_ok = true;

  while (remaining > 0) {
    const int available = client.available();
    if (available > 0) {
      const size_t wanted =
          static_cast<size_t>(min(remaining, min(available, static_cast<int>(sizeof(chunk)))));
      const int received = client.read(chunk, wanted);
      if (received <= 0) continue;
      last_data_ms = millis();
      if (Update.write(chunk, static_cast<size_t>(received)) != static_cast<size_t>(received)) {
        write_ok = false;
        break;
      }
      remaining -= received;
      const int percent = ((contentLength - remaining) * 100) / contentLength;
      if (percent / 10 != last_logged_percent / 10) {
        last_logged_percent = percent;
        logbuf::printf("web OTA progress: %d%%\n", percent);
      }
    } else {
      if (!client.connected() || (millis() - last_data_ms) > 15000) {
        write_ok = false;
        break;
      }
      delay(1);
    }
  }

  if (!write_ok || remaining != 0 || !Update.end() || !Update.isFinished()) {
    const unsigned error = static_cast<unsigned>(Update.getError());
    Update.abort();
    logbuf::printf("web OTA failed: remaining=%d error=%u\n", remaining, error);
    events::addf("ERROR", "web OTA failed: remaining=%d error=%u", remaining, error);
    httpWriteSimple(client, "500 Internal Server Error", "application/json; charset=utf-8",
                    "{\"ok\":false,\"error\":\"update_write_failed\"}\n");
    return;
  }

  logbuf::println("web OTA complete; rebooting");
  events::add("INFO", "web OTA complete; rebooting");
  httpWriteSimple(client, "200 OK", "application/json; charset=utf-8",
                  "{\"ok\":true,\"rebooting\":true}\n");
  client.flush();
  delay(500);
  ESP.restart();
}

static void httpHandleClient(WiFiClient& client) {
  const uint32_t deadline = millis() + kHttpHeaderTimeoutMs;
  String line;
  if (!httpReadLineYielding(client, line, deadline)) return;
  line.trim();
  if (line.length() == 0) {
    httpWriteSimple(client, "400 Bad Request", "text/plain; charset=utf-8", "bad request\n");
    return;
  }

  int sp1 = line.indexOf(' ');
  int sp2 = (sp1 >= 0) ? line.indexOf(' ', sp1 + 1) : -1;
  String method = (sp1 >= 0) ? line.substring(0, sp1) : String();
  String path = (sp1 >= 0 && sp2 >= 0) ? line.substring(sp1 + 1, sp2) : String();

  int contentLength = 0;
  String otaPassword;
  while (client.connected()) {
    String h;
    if (!httpReadLineYielding(client, h, deadline)) return;
    h.trim();
    if (h.length() == 0) break;
    String hu = h;
    hu.toLowerCase();
    if (hu.startsWith("content-length:")) {
      contentLength = h.substring(strlen("Content-Length:")).toInt();
    } else if (hu.startsWith("x-ota-password:")) {
      otaPassword = h.substring(strlen("X-OTA-Password:"));
      otaPassword.trim();
    }
  }

  if (method == "GET" && (path == "/" || path.startsWith("/?"))) {
    httpWriteProgmem(client, "200 OK", "text/html; charset=utf-8", kIndexHtml);
    return;
  }
  if (method == "GET" && (path == "/favicon.png" || path == "/favicon.ico" || path == "/favicon.svg")) {
    httpWriteBinary(client, "200 OK", "image/png", kFaviconPng, kFaviconPngLen);
    return;
  }

  if (method == "GET" && path == "/api/status") {
    char buf[2200];
    fillStatusJson(buf, sizeof(buf));
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", buf);
    return;
  }

  if (method == "GET" && path == "/api/bookmarks") {
    char buf[2800];
    if (!bookmarks::writeListJson(buf, sizeof(buf))) {
      httpWriteSimple(client, "500 Internal Server Error", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"too_big\"}\n");
      return;
    }
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", buf);
    return;
  }

  if (method == "POST" && path == "/api/bookmarks") {
    String body = httpReadBody(client, contentLength);
    String name;
    float az = 0, el = 0;
    if (!parseJsonString(body, "\"name\"", name) || !parseJsonNumber(body, "\"az\"", az) ||
        !parseJsonNumber(body, "\"el\"", el)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_json\"}\n");
      return;
    }
    if (bookmarks::count() >= bookmarks::kMax) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"full\"}\n");
      return;
    }
    const int id = bookmarks::add(name.c_str(), az, el);
    if (id < 0) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_bookmark\"}\n");
      return;
    }
    char ok[64];
    snprintf(ok, sizeof(ok), "{\"ok\":true,\"id\":%d}\n", id);
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", ok);
    return;
  }

  if (method == "POST" && path == "/api/bookmarks/update") {
    String body = httpReadBody(client, contentLength);
    String name;
    float idf = 0, az = 0, el = 0;
    if (!parseJsonNumber(body, "\"id\"", idf) || !parseJsonString(body, "\"name\"", name) ||
        !parseJsonNumber(body, "\"az\"", az) || !parseJsonNumber(body, "\"el\"", el)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_json\"}\n");
      return;
    }
    const int id = static_cast<int>(idf);
    if (!bookmarks::update(id, name.c_str(), az, el)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_bookmark\"}\n");
      return;
    }
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "POST" && path == "/api/bookmarks/delete") {
    String body = httpReadBody(client, contentLength);
    float idf = 0;
    if (!parseJsonNumber(body, "\"id\"", idf)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_json\"}\n");
      return;
    }
    if (!bookmarks::remove(static_cast<int>(idf))) {
      httpWriteSimple(client, "404 Not Found", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"missing\"}\n");
      return;
    }
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "GET" && path == "/api/config") {
    char buf[2200];
    fillStatusJson(buf, sizeof(buf));
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", buf);
    return;
  }

  if (method == "POST" && path == "/api/ota/web") {
    if (!otaPasswordMatches(otaPassword)) {
      logbuf::println("web OTA rejected: bad password");
      httpWriteSimple(client, "401 Unauthorized", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_ota_password\"}\n");
      return;
    }
    httpHandleFirmwareUpload(client, contentLength);
    return;
  }

  if (method == "POST" && path == "/api/config") {
    String body = httpReadBody(client, contentLength);
    bool any = false;
    auto needF = [&](const char* key, float& dest, float lo, float hi) -> bool {
      if (!jsonKeyPresent(body, key)) return true;
      float v = 0;
      if (!parseJsonNumber(body, key, v) || v < lo || v > hi) return false;
      dest = v;
      any = true;
      return true;
    };

    portENTER_CRITICAL(&g_cfg_mux);
    float az_spd = g_cfg_az_steps_per_deg, el_spd = g_cfg_el_steps_per_deg, north = g_cfg_az_north_offset_deg;
    float park_az = g_cfg_park_az_deg, park_el = g_cfg_park_el_deg;
    float vmax_az = g_cfg_vmax_az, vmax_el = g_cfg_vmax_el, accel_az = g_cfg_accel_az, accel_el = g_cfg_accel_el;
    float home_az = g_cfg_home_speed_az, home_el = g_cfg_home_speed_el;
    float deadband = g_cfg_deadband_deg;
    bool home_boot = g_cfg_home_on_boot, rezero_00 = g_cfg_rezero_on_00, az_inv = g_cfg_az_dir_invert,
         el_inv = g_cfg_el_dir_invert, idle_disable = g_cfg_idle_disable;
    int sg_az = g_cfg_sg_th_az, sg_el = g_cfg_sg_th_el;
    uint16_t irun_az = g_cfg_irun_az, irun_el = g_cfg_irun_el;
    uint16_t ihold_az = g_cfg_ihold_az, ihold_el = g_cfg_ihold_el;
    bool spread_az = g_cfg_spread_az, spread_el = g_cfg_spread_el;
    uint8_t toff_az = g_cfg_toff_az, toff_el = g_cfg_toff_el;
    uint8_t tbl_az = g_cfg_tbl_az, tbl_el = g_cfg_tbl_el;
    uint8_t hstrt_az = g_cfg_hstrt_az, hstrt_el = g_cfg_hstrt_el;
    uint8_t hend_az = g_cfg_hend_az, hend_el = g_cfg_hend_el;
    portEXIT_CRITICAL(&g_cfg_mux);

    bool set_user_az = false;
    float user_az_override = 0.0f;

    if (!needF("\"az_steps_per_deg\"", az_spd, 0.1f, 100000.f) ||
        !needF("\"el_steps_per_deg\"", el_spd, 0.1f, 100000.f) ||
        !needF("\"az_north_offset_deg\"", north, -360.f, 360.f) ||
        !needF("\"park_az_deg\"", park_az, kAzUserMinDeg, kAzUserMaxDeg) ||
        !needF("\"park_el_deg\"", park_el, kElUserMinDeg, kElUserMaxDeg) ||
        !needF("\"vmax_az\"", vmax_az, 0.1f, 100.f) || !needF("\"vmax_el\"", vmax_el, 0.1f, 100.f) ||
        !needF("\"accel_az\"", accel_az, 0.1f, 1000.f) || !needF("\"accel_el\"", accel_el, 0.1f, 1000.f) ||
        !needF("\"home_speed_az\"", home_az, 0.1f, 50.f) ||
        !needF("\"home_speed_el\"", home_el, 0.1f, 50.f) ||
        !needF("\"deadband_deg\"", deadband, kGotoDeadbandDegMin, kGotoDeadbandDegMax)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_value\"}\n");
      return;
    }

    if (jsonKeyPresent(body, "\"user_az_deg\"")) {
      float v = 0;
      if (!parseJsonNumber(body, "\"user_az_deg\"", v) || v < kAzOverrideMinDeg || v > kAzOverrideMaxDeg) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_user_az\"}\n");
        return;
      }
      user_az_override = v;
      set_user_az = true;
      any = true;
    }

    bool found = false;
    if (!parseJsonBoolField(body, "\"home_on_boot\"", home_boot, found)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_json\"}\n");
      return;
    }
    if (found) any = true;
    if (!parseJsonBoolField(body, "\"rezero_on_00\"", rezero_00, found)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_json\"}\n");
      return;
    }
    if (found) any = true;
    if (!parseJsonBoolField(body, "\"az_dir_invert\"", az_inv, found)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_json\"}\n");
      return;
    }
    if (found) any = true;
    if (!parseJsonBoolField(body, "\"el_dir_invert\"", el_inv, found)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_json\"}\n");
      return;
    }
    if (found) any = true;
    if (!parseJsonBoolField(body, "\"idle_disable_drivers\"", idle_disable, found)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_json\"}\n");
      return;
    }
    if (found) any = true;

    if (jsonKeyPresent(body, "\"sg_th_az\"")) {
      float v = 0;
      if (!parseJsonNumber(body, "\"sg_th_az\"", v) || v < 0 || v > 255) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_sg\"}\n");
        return;
      }
      sg_az = static_cast<int>(v);
      any = true;
    }
    if (jsonKeyPresent(body, "\"sg_th_el\"")) {
      float v = 0;
      if (!parseJsonNumber(body, "\"sg_th_el\"", v) || v < 0 || v > 255) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_sg\"}\n");
        return;
      }
      sg_el = static_cast<int>(v);
      any = true;
    }
    auto needU16 = [&](const char* key, uint16_t& dest, float lo, float hi) -> bool {
      if (!jsonKeyPresent(body, key)) return true;
      float v = 0;
      if (!parseJsonNumber(body, key, v) || v < lo || v > hi) return false;
      dest = static_cast<uint16_t>(v);
      any = true;
      return true;
    };
    auto needU8 = [&](const char* key, uint8_t& dest, float lo, float hi) -> bool {
      if (!jsonKeyPresent(body, key)) return true;
      float v = 0;
      if (!parseJsonNumber(body, key, v) || v < lo || v > hi) return false;
      dest = static_cast<uint8_t>(v);
      any = true;
      return true;
    };
    auto needTbl = [&](const char* key, uint8_t& dest) -> bool {
      if (!jsonKeyPresent(body, key)) return true;
      float v = 0;
      if (!parseJsonNumber(body, key, v) || !(v == 16.f || v == 24.f || v == 36.f || v == 54.f)) {
        return false;
      }
      dest = static_cast<uint8_t>(v);
      any = true;
      return true;
    };
    auto applyLegacyToBoth = [&](const char* oldKey, const char* azKey, const char* elKey) -> bool {
      return jsonKeyPresent(body, oldKey) && !jsonKeyPresent(body, azKey) && !jsonKeyPresent(body, elKey);
    };

    if (!needU16("\"irun_ma\"", irun_az, 100, 2000) || !needU16("\"irun_ma_az\"", irun_az, 100, 2000) ||
        !needU16("\"irun_ma_el\"", irun_el, 100, 2000)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_irun\"}\n");
      return;
    }
    if (applyLegacyToBoth("\"irun_ma\"", "\"irun_ma_az\"", "\"irun_ma_el\"")) irun_el = irun_az;

    if (!needU16("\"ihold_ma\"", ihold_az, 50, 2000) || !needU16("\"ihold_ma_az\"", ihold_az, 50, 2000) ||
        !needU16("\"ihold_ma_el\"", ihold_el, 50, 2000)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_ihold\"}\n");
      return;
    }
    if (applyLegacyToBoth("\"ihold_ma\"", "\"ihold_ma_az\"", "\"ihold_ma_el\"")) ihold_el = ihold_az;

    if (!parseJsonBoolField(body, "\"use_spreadcycle\"", spread_az, found)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_json\"}\n");
      return;
    }
    if (found) any = true;
    const bool legacy_spread = found && applyLegacyToBoth("\"use_spreadcycle\"", "\"use_spreadcycle_az\"",
                                                         "\"use_spreadcycle_el\"");
    if (!parseJsonBoolField(body, "\"use_spreadcycle_az\"", spread_az, found)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_json\"}\n");
      return;
    }
    if (found) any = true;
    if (!parseJsonBoolField(body, "\"use_spreadcycle_el\"", spread_el, found)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_json\"}\n");
      return;
    }
    if (found) any = true;
    if (legacy_spread) spread_el = spread_az;

    if (!needU8("\"toff\"", toff_az, kTmcToffMin, kTmcToffMax) ||
        !needU8("\"toff_az\"", toff_az, kTmcToffMin, kTmcToffMax) ||
        !needU8("\"toff_el\"", toff_el, kTmcToffMin, kTmcToffMax)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_toff\"}\n");
      return;
    }
    if (applyLegacyToBoth("\"toff\"", "\"toff_az\"", "\"toff_el\"")) toff_el = toff_az;

    if (!needTbl("\"tbl\"", tbl_az) || !needTbl("\"tbl_az\"", tbl_az) || !needTbl("\"tbl_el\"", tbl_el)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_tbl\"}\n");
      return;
    }
    if (applyLegacyToBoth("\"tbl\"", "\"tbl_az\"", "\"tbl_el\"")) tbl_el = tbl_az;

    if (!needU8("\"hstrt\"", hstrt_az, kTmcHstrtMin, kTmcHstrtMax) ||
        !needU8("\"hstrt_az\"", hstrt_az, kTmcHstrtMin, kTmcHstrtMax) ||
        !needU8("\"hstrt_el\"", hstrt_el, kTmcHstrtMin, kTmcHstrtMax)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_hstrt\"}\n");
      return;
    }
    if (applyLegacyToBoth("\"hstrt\"", "\"hstrt_az\"", "\"hstrt_el\"")) hstrt_el = hstrt_az;

    if (!needU8("\"hend\"", hend_az, kTmcHendMin, kTmcHendMax) ||
        !needU8("\"hend_az\"", hend_az, kTmcHendMin, kTmcHendMax) ||
        !needU8("\"hend_el\"", hend_el, kTmcHendMin, kTmcHendMax)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_hend\"}\n");
      return;
    }
    if (applyLegacyToBoth("\"hend\"", "\"hend_az\"", "\"hend_el\"")) hend_el = hend_az;

    if (!any) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"empty\"}\n");
      return;
    }

    if (set_user_az) {
      if (home::busy() || steppers::isRunning() || g_az_unwind_pending) {
        httpWriteSimple(client, "409 Conflict", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"busy\"}\n");
        return;
      }
    }

    portENTER_CRITICAL(&g_cfg_mux);
    g_cfg_az_steps_per_deg = az_spd;
    g_cfg_el_steps_per_deg = el_spd;
    g_cfg_az_north_offset_deg = north;
    g_cfg_park_az_deg = park_az;
    g_cfg_park_el_deg = park_el;
    g_cfg_vmax_az = vmax_az;
    g_cfg_vmax_el = vmax_el;
    g_cfg_accel_az = accel_az;
    g_cfg_accel_el = accel_el;
    g_cfg_home_speed_az = home_az;
    g_cfg_home_speed_el = home_el;
    g_cfg_deadband_deg = deadband;
    g_cfg_home_on_boot = home_boot;
    g_cfg_rezero_on_00 = rezero_00;
    g_cfg_idle_disable = idle_disable;
    g_cfg_az_dir_invert = az_inv;
    g_cfg_el_dir_invert = el_inv;
    g_cfg_sg_th_az = sg_az;
    g_cfg_sg_th_el = sg_el;
    g_cfg_irun_az = irun_az;
    g_cfg_irun_el = irun_el;
    g_cfg_ihold_az = ihold_az;
    g_cfg_ihold_el = ihold_el;
    g_cfg_spread_az = spread_az;
    g_cfg_spread_el = spread_el;
    g_cfg_toff_az = toff_az;
    g_cfg_toff_el = toff_el;
    g_cfg_tbl_az = tbl_az;
    g_cfg_tbl_el = tbl_el;
    g_cfg_hstrt_az = hstrt_az;
    g_cfg_hstrt_el = hstrt_el;
    g_cfg_hend_az = hend_az;
    g_cfg_hend_el = hend_el;
    portEXIT_CRITICAL(&g_cfg_mux);
    pushMotionConfig();
    persistCfgToPrefs();
    if (!g_estop && !idle_disable) {
      steppers::setDriversEnabled(true);
    }

    if (set_user_az) {
      // Apply after north offset / steps-per-deg so conversion uses the new config.
      steppers::setUserAzDeg(user_az_override);
      persistPoseNow();
      g_prev_user_az_for_zero = steppers::userAzDeg();
      home::setHomed(false);
      logbuf::printf("az override: user az set to %.2f (NVS saved)\n",
                     static_cast<double>(steppers::userAzDeg()));
    }

    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "POST" && path == "/api/estop/on") {
    engageEstop();
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true,\"estop\":true}\n");
    return;
  }
  if (method == "POST" && path == "/api/estop/off") {
    g_estop = false;
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true,\"estop\":false}\n");
    return;
  }
  // RFI isolate: both ENN pins. Step/dir keep running so ESP32 pulse noise can be compared
  // with coils powered vs dead.
  if (method == "POST" && path == "/api/drivers/off") {
    steppers::setDriversEnHoldOff(true);
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8",
                    "{\"ok\":true,\"drivers_enabled\":false,\"drivers_en_hold_off\":true}\n");
    return;
  }
  if (method == "POST" && path == "/api/drivers/on") {
    steppers::setDriversEnHoldOff(false);
    if (!g_estop) steppers::setDriversEnabled(true);
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8",
                    "{\"ok\":true,\"drivers_enabled\":true,\"drivers_en_hold_off\":false}\n");
    return;
  }
  if (method == "POST" && path == "/api/remote/lock") {
    setRemoteLock(true);
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8",
                    "{\"ok\":true,\"remote_lock\":true}\n");
    return;
  }
  if (method == "POST" && path == "/api/remote/unlock") {
    setRemoteLock(false);
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8",
                    "{\"ok\":true,\"remote_lock\":false}\n");
    return;
  }
  if (method == "POST" && path == "/api/stop") {
    cmdStopNoReply();
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "POST" && path == "/api/el/zero") {
    if (g_estop) {
      httpWriteSimple(client, "423 Locked", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"estop\"}\n");
      return;
    }
    float home_speed_el;
    portENTER_CRITICAL(&g_cfg_mux);
    home_speed_el = g_cfg_home_speed_el;
    portEXIT_CRITICAL(&g_cfg_mux);
    g_has_target = false;
    g_move_dir = 0;
    if (!home::startHomeEl(home_speed_el)) {
      httpWriteSimple(client, "409 Conflict", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"busy\"}\n");
      return;
    }
    logbuf::println("elevation zero: seeking min endstop");
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8",
                    "{\"ok\":true,\"homing_el\":true}\n");
    return;
  }

  if (method == "POST" && path == "/api/cal/el/manual/start") {
    if (g_estop) {
      httpWriteSimple(client, "423 Locked", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"estop\"}\n");
      return;
    }
    float home_speed_el;
    portENTER_CRITICAL(&g_cfg_mux);
    home_speed_el = g_cfg_home_speed_el;
    portEXIT_CRITICAL(&g_cfg_mux);
    g_has_target = false;
    g_move_dir = 0;
    g_manual_el_jog_dir = 0;
    if (!home::startHomeEl(home_speed_el)) {
      httpWriteSimple(client, "409 Conflict", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"busy\"}\n");
      return;
    }
    g_manual_el_cal_active = true;
    logbuf::println("manual el cal: homing to 0 deg; then jog to physical 90 deg");
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8",
                    "{\"ok\":true,\"manual_el_cal\":true,\"phase\":\"homing_zero\"}\n");
    return;
  }

  if (method == "POST" && path == "/api/cal/el/manual/jog") {
    if (g_estop) {
      httpWriteSimple(client, "423 Locked", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"estop\"}\n");
      return;
    }
    if (!g_manual_el_cal_active || home::busy() || home::phase() != home::Phase::Done) {
      httpWriteSimple(client, "409 Conflict", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"home_zero_first\"}\n");
      return;
    }
    if (steppers::isRunning()) {
      httpWriteSimple(client, "409 Conflict", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"motion_busy\"}\n");
      return;
    }
    String body = httpReadBody(client, contentLength);
    float dirf = 0.0f, step = 1.0f;
    (void)parseJsonNumber(body, "\"dir\"", dirf);
    (void)parseJsonNumber(body, "\"step\"", step);
    if (!(dirf > 0.0f || dirf < 0.0f)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_dir\"}\n");
      return;
    }
    if (step != 1.0f && step != 5.0f && step != 10.0f) step = 1.0f;
    const int dir = dirf > 0.0f ? 1 : -1;
    if ((dir > 0 && limits::elMaxActive()) || (dir < 0 && limits::elMinActive())) {
      httpWriteSimple(client, "409 Conflict", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"endstop_active\"}\n");
      return;
    }
    g_has_target = false;
    g_move_dir = 0;
    g_manual_el_jog_dir = dir;
    steppers::setDriversEnabled(true);
    steppers::clearStall();
    // Bypass the 0..90 software clamp. Jog distance uses the old estimate;
    // capture uses the raw accumulated step count from the zero endstop.
    steppers::testJogRelative(false, dir, step);
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "POST" && path == "/api/cal/el/manual/capture90") {
    if (!g_manual_el_cal_active || home::phase() != home::Phase::Done) {
      httpWriteSimple(client, "409 Conflict", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"manual_cal_not_started\"}\n");
      return;
    }
    if (steppers::isRunning()) {
      httpWriteSimple(client, "409 Conflict", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"motion_busy\"}\n");
      return;
    }
    const int32_t raw_steps = steppers::elSteps();
    const int32_t steps = raw_steps < 0 ? -raw_steps : raw_steps;
    if (steps < 100) {
      httpWriteSimple(client, "409 Conflict", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"too_few_steps\"}\n");
      return;
    }
    const float steps_per_deg = static_cast<float>(steps) / 90.0f;
    portENTER_CRITICAL(&g_cfg_mux);
    g_cfg_el_steps_per_deg = steps_per_deg;
    portEXIT_CRITICAL(&g_cfg_mux);
    pushMotionConfig();
    steppers::setElSteps(steps);
    persistCfgToPrefs();
    g_manual_el_cal_active = false;
    g_manual_el_jog_dir = 0;
    logbuf::printf("manual el cal complete: steps=%ld steps/deg=%.3f\n", static_cast<long>(steps),
                   static_cast<double>(steps_per_deg));
    char out[180];
    snprintf(out, sizeof(out), "{\"ok\":true,\"steps\":%ld,\"steps_per_deg\":%.5f}\n",
             static_cast<long>(steps), static_cast<double>(steps_per_deg));
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", out);
    return;
  }

  if (method == "POST" && path == "/api/az/zero") {
    if (g_estop) {
      httpWriteSimple(client, "423 Locked", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"estop\"}\n");
      return;
    }
    float home_speed_az;
    portENTER_CRITICAL(&g_cfg_mux);
    home_speed_az = g_cfg_home_speed_az;
    portEXIT_CRITICAL(&g_cfg_mux);
    g_has_target = false;
    g_move_dir = 0;
    if (!home::startHomeAz(home_speed_az)) {
      httpWriteSimple(client, "409 Conflict", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"busy\"}\n");
      return;
    }
    logbuf::println("azimuth zero: seeking reed from saved position");
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8",
                    "{\"ok\":true,\"homing_az\":true}\n");
    return;
  }

  if (method == "POST" && path == "/api/drivers/test") {
    // Register-only test: no step pulses and no motor movement.
    if (steppers::isRunning() || home::busy()) {
      httpWriteSimple(client, "409 Conflict", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"stop_motion_first\"}\n");
      return;
    }
    steppers::testDriverCommunication();
    const steppers::DriverCommunication az = steppers::azCommunication();
    const steppers::DriverCommunication el = steppers::elCommunication();
    char buf[360];
    snprintf(buf, sizeof(buf),
             "{\"ok\":%s,\"az\":{\"ok\":%s,\"status\":\"%s\",\"code\":%u,\"version\":%u,\"ifcnt\":%u},"
             "\"el\":{\"ok\":%s,\"status\":\"%s\",\"code\":%u,\"version\":%u,\"ifcnt\":%u}}\n",
             (az.ok && el.ok) ? "true" : "false", az.ok ? "true" : "false",
             steppers::communicationText(az.test_code), static_cast<unsigned>(az.test_code),
             static_cast<unsigned>(az.version), static_cast<unsigned>(az.ifcnt), el.ok ? "true" : "false",
             steppers::communicationText(el.test_code), static_cast<unsigned>(el.test_code),
             static_cast<unsigned>(el.version), static_cast<unsigned>(el.ifcnt));
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", buf);
    return;
  }

  if (method == "POST" && path == "/api/home") {
    if (g_estop) {
      httpWriteSimple(client, "423 Locked", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"estop\"}\n");
      return;
    }
    float haz, hel;
    portENTER_CRITICAL(&g_cfg_mux);
    haz = g_cfg_home_speed_az;
    hel = g_cfg_home_speed_el;
    portEXIT_CRITICAL(&g_cfg_mux);
    g_has_target = false;
    g_move_dir = 0;
    if (!home::startHome(haz, hel)) {
      httpWriteSimple(client, "409 Conflict", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"busy\"}\n");
      return;
    }
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "POST" && (path == "/api/cal/az" || path == "/api/cal/el")) {
    if (g_estop) {
      httpWriteSimple(client, "423 Locked", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"estop\"}\n");
      return;
    }
    float haz, hel;
    portENTER_CRITICAL(&g_cfg_mux);
    haz = g_cfg_home_speed_az;
    hel = g_cfg_home_speed_el;
    portEXIT_CRITICAL(&g_cfg_mux);
    g_has_target = false;
    g_move_dir = 0;
    bool ok = (path == "/api/cal/az") ? home::startCalAz(haz) : home::startCalEl(hel);
    if (!ok) {
      httpWriteSimple(client, "409 Conflict", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"busy\"}\n");
      return;
    }
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "POST" && path == "/api/test/jog") {
    if (g_estop) {
      httpWriteSimple(client, "423 Locked", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"estop\"}\n");
      return;
    }
    String body = httpReadBody(client, contentLength);
    String axis;
    float dirf = 0;
    if (!parseJsonString(body, "\"axis\"", axis) || !parseJsonNumber(body, "\"dir\"", dirf)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_json\"}\n");
      return;
    }
    axis.toLowerCase();
    steppers::setDriversEnabled(true);
    steppers::clearStall();
    steppers::testJogRelative(axis != "el", dirf >= 0 ? 1 : -1, kTestJogDegDefault);
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "POST" && path == "/api/az/unwind") {
    if (g_estop) {
      httpWriteSimple(client, "423 Locked", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"estop\"}\n");
      return;
    }
    String body = httpReadBody(client, contentLength);
    float dirf = 0;
    if (!parseJsonNumber(body, "\"dir\"", dirf) || dirf == 0.0f) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_json\"}\n");
      return;
    }
    if (!startAzForceUnwind(dirf >= 0 ? 1 : -1)) {
      httpWriteSimple(client, "409 Conflict", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"busy\"}\n");
      return;
    }
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "POST" && path == "/api/az/wrap") {
    String body = httpReadBody(client, contentLength);
    float dirf = 0;
    if (!parseJsonNumber(body, "\"dir\"", dirf) || dirf == 0.0f) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_json\"}\n");
      return;
    }
    if (!startAzWrapShift(dirf >= 0 ? 1 : -1)) {
      httpWriteSimple(client, "409 Conflict", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"busy\"}\n");
      return;
    }
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "POST" && (path == "/api/step" || path == "/api/goto" || path == "/api/park")) {
    if (g_estop) {
      httpWriteSimple(client, "423 Locked", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"estop\"}\n");
      return;
    }
    if (path == "/api/park") {
      if (!startParkSequence()) {
        httpWriteSimple(client, "409 Conflict", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"busy\"}\n");
        return;
      }
      httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
      return;
    }
    String body = httpReadBody(client, contentLength);
    if (path == "/api/goto") {
      float az = 0, el = 0;
      if (!parseJsonColonNumber(body, "\"az\":", az) || !parseJsonColonNumber(body, "\"el\":", el)) {
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      applyTarget(az, el);
      httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
      return;
    }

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
    float az = steppers::userAzDeg();
    float el = steppers::userElDeg();
    if (axisAz) az = clampAz(az + (dirf > 0 ? step : -step));
    else el += (dirf > 0 ? step : -step);
    applyTarget(az, el, false);
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "GET" && path == "/api/events") {
    static char out[2200];
    const size_t n = events::copyText(out, sizeof(out));
    client.printf("HTTP/1.1 200 OK\r\n");
    client.print("Connection: close\r\n");
    client.print("Content-Type: text/plain; charset=utf-8\r\n");
    client.printf("X-Event-Count: %u\r\n", static_cast<unsigned>(events::count()));
    client.printf("X-Boot-Count: %u\r\n", static_cast<unsigned>(events::bootCount()));
    client.printf("Content-Length: %u\r\n", static_cast<unsigned>(n));
    client.print("\r\n");
    if (n) httpWriteRaw(client, out, n);
    return;
  }
  if (method == "POST" && path == "/api/events/clear") {
    events::clear();
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8",
                    "{\"ok\":true}\n");
    return;
  }

  if (method == "GET" && path.startsWith("/api/log")) {
    uint32_t since = 0;
    int q = path.indexOf('?');
    if (q >= 0) {
      String qs = path.substring(q + 1);
      int p = qs.indexOf("since=");
      if (p >= 0) since = static_cast<uint32_t>(qs.substring(p + 6).toInt());
    }
    static char out[1024];
    uint32_t next = since;
    size_t n = logbuf::readSince(since, out, sizeof(out) - 1, next);
    out[n] = 0;
    client.printf("HTTP/1.1 200 OK\r\n");
    client.print("Connection: close\r\n");
    client.printf("Content-Type: text/plain; charset=utf-8\r\n");
    client.printf("X-Log-Cursor: %u\r\n", static_cast<unsigned>(next));
    client.printf("Content-Length: %u\r\n", static_cast<unsigned>(strlen(out)));
    client.print("\r\n");
    httpWriteRaw(client, out, strlen(out));
    return;
  }

  httpWriteSimple(client, "404 Not Found", "text/plain; charset=utf-8", "not found\n");
}

static void httpTask(void* /*param*/) {
  WiFiServer server(80);
  server.begin();
  logbuf::println("http listening on 80");
  for (;;) {
    WiFiClient client = server.available();
    if (client) {
      client.setTimeout(50);
      client.setNoDelay(true);
      httpHandleClient(client);
      client.stop();
    }
    delay(2);
  }
}

void rotator_app_setup() {
  Serial.begin(115200);
  // USB-C CDC (USB Serial/JTAG) does not exist until the host opens the port.
  const uint32_t serial_wait = millis();
  while (!Serial && (millis() - serial_wait) < 3000) {
    delay(10);
  }
  delay(50);
  logbuf::init();
  events::begin();
  logbuf::println("CozmoSAT Rotator boot (USB CDC 115200)");
  {
    const esp_reset_reason_t rr = esp_reset_reason();
    const char* why = "other";
    switch (rr) {
      case ESP_RST_POWERON:
        why = "power_on";
        break;
      case ESP_RST_EXT:
        why = "external_reset";
        break;
      case ESP_RST_SW:
        why = "software";  // ESP.restart / OTA
        break;
      case ESP_RST_PANIC:
        why = "panic";
        break;
      case ESP_RST_INT_WDT:
        why = "interrupt_wdt";
        break;
      case ESP_RST_TASK_WDT:
        why = "task_wdt";
        break;
      case ESP_RST_WDT:
        why = "other_wdt";
        break;
      case ESP_RST_DEEPSLEEP:
        why = "deepsleep";
        break;
      case ESP_RST_BROWNOUT:
        why = "brownout";
        break;
      case ESP_RST_SDIO:
        why = "sdio";
        break;
      default:
        break;
    }
    logbuf::printf("reset_reason=%d (%s)\n", static_cast<int>(rr), why);
    const char* lvl = "INFO";
    if (rr == ESP_RST_BROWNOUT || rr == ESP_RST_PANIC || rr == ESP_RST_INT_WDT ||
        rr == ESP_RST_TASK_WDT || rr == ESP_RST_WDT) {
      lvl = "ERROR";
    } else if (rr == ESP_RST_SW || rr == ESP_RST_EXT) {
      lvl = "WARN";
    }
    events::addf(lvl, "boot reset_reason=%s", why);
  }

  limits::begin();
  home::begin();
  if (!steppers::begin()) {
    logbuf::println("FATAL: steppers begin failed");
    events::add("FATAL", "steppers begin failed");
  }

  loadCfgFromPrefs();
  bookmarks::begin();
  pushMotionConfig();

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.persistent(false);
  if (!WIFI_SSID[0] || strcmp(WIFI_SSID, "YOUR_WIFI_SSID") == 0) {
    logbuf::println("wifi: SSID not set — copy platformio.local.ini.example and rebuild");
  }
  logbuf::printf("wifi connecting ssid=%s\n", WIFI_SSID);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  const uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && (millis() - start) < kWifiConnectTimeoutMs) {
    delay(250);
  }
  if (WiFi.status() == WL_CONNECTED) {
    onWifiConnected();
  } else {
    logbuf::println("wifi FAILED — will keep retrying");
    events::add("WARN", "wifi connect failed at boot");
    g_wifi_next_attempt_ms = millis() + kWifiReconnectIntervalMs;
  }

  xTaskCreatePinnedToCore(controlTask, "control", 6144, nullptr, 2, nullptr, 1);
  xTaskCreatePinnedToCore(tcpTask, "rotctl", 6144, nullptr, 1, nullptr, 0);
  xTaskCreatePinnedToCore(httpTask, "http", 8192, nullptr, 1, nullptr, 0);

  bool home_boot = false;
  portENTER_CRITICAL(&g_cfg_mux);
  home_boot = g_cfg_home_on_boot;
  portEXIT_CRITICAL(&g_cfg_mux);
  if (home_boot && !g_estop) {
    logbuf::println("home_on_boot: starting");
    home::startHome(g_cfg_home_speed_az, g_cfg_home_speed_el);
  } else {
    logbuf::println("home_on_boot disabled — use Test jog / Home when ready");
  }
}

void rotator_app_loop() {
  maintainWifi();
  events::pollNtpSync();
  if (g_wifi_connected && strlen(OTA_PASSWORD) > 0) {
    ArduinoOTA.handle();
  }
  delay(5);
}
