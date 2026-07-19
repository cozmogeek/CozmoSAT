#include "limits_home.h"

#include <Arduino.h>
#include <cmath>
#include <cstring>

#include "config.h"
#include "log_buffer.h"
#include "stepper_motion.h"

namespace limits {
namespace {

bool g_reed = false;
bool g_el_min = false;
bool g_el_max = false;
bool g_reed_prev = false;
bool g_reed_rise = false;
bool g_reed_fall = false;

static bool activeLevel(int pin, bool activeLow) {
  const int v = digitalRead(pin);
  return activeLow ? (v == LOW) : (v == HIGH);
}

}  // namespace

void begin() {
  pinMode(kAzReedPin, INPUT_PULLUP);
  pinMode(kElMinPin, INPUT_PULLUP);
  pinMode(kElMaxPin, INPUT_PULLUP);
  sampleEdges();
  g_reed_prev = g_reed;
  g_reed_rise = false;
  g_reed_fall = false;
}

bool reedActive() { return g_reed; }
bool elMinActive() { return g_el_min; }
bool elMaxActive() { return g_el_max; }

bool reedRising() { return g_reed_rise; }
bool reedFalling() { return g_reed_fall; }

void sampleEdges() {
  g_reed = activeLevel(kAzReedPin, kReedActiveLow);
  g_el_min = activeLevel(kElMinPin, kElMinActiveLow);
  g_el_max = activeLevel(kElMaxPin, kElMaxActiveLow);
  g_reed_rise = g_reed && !g_reed_prev;
  g_reed_fall = !g_reed && g_reed_prev;
  g_reed_prev = g_reed;
}

}  // namespace limits

namespace home {
namespace {

Phase g_phase = Phase::Idle;
bool g_homed = false;
char g_err[48] = {0};
float g_home_az_spd = kHomeSpeedAzDegPerSecDefault;
float g_home_el_spd = kHomeSpeedElDegPerSecDefault;
float g_cal_az_spd = 0.0f;
int32_t g_cal_az_start = 0;
float g_cal_az_spd_result = 0.0f;
float g_cal_el_spd_result = 0.0f;
bool g_cal_az_done = false;
bool g_cal_el_done = false;
// Az cal: measure rising→rising while rotating right (equivalent edges = true 360°).
bool g_cal_az_marked = false;   // saw first CW reed rising
bool g_cal_az_cleared = false;  // reed has been inactive since last mark/enter
uint32_t g_phase_started_ms = 0;

static void driveAzRightCal() {
  steppers::MotionConfig cfg = steppers::config();
  cfg.vmax_az_deg_s = g_cal_az_spd;
  steppers::applyConfig(cfg);
  steppers::startJog(1 << 4 /*RIGHT*/, 1.0f);
}

static void driveAzLeftCal() {
  steppers::MotionConfig cfg = steppers::config();
  cfg.vmax_az_deg_s = g_cal_az_spd;
  steppers::applyConfig(cfg);
  steppers::startJog(1 << 3 /*LEFT*/, 1.0f);
}

static void setErr(const char* msg) {
  strncpy(g_err, msg, sizeof(g_err) - 1);
  g_err[sizeof(g_err) - 1] = 0;
  g_phase = Phase::Error;
  steppers::stop();
  logbuf::printf("home error: %s\n", msg);
}

static void enter(Phase p) {
  g_phase = p;
  g_phase_started_ms = millis();
  logbuf::printf("home phase: %s\n", phaseName());
}

static bool timedOut(uint32_t limitMs) { return (millis() - g_phase_started_ms) > limitMs; }

static void driveAzTowardReed() {
  // Left / CCW seeks reed per plan ("hit reed rotating left").
  steppers::MotionConfig cfg = steppers::config();
  cfg.vmax_az_deg_s = g_home_az_spd;
  steppers::applyConfig(cfg);
  steppers::startJog(1 << 3 /*LEFT*/, 1.0f);
}

static void driveElTowardMin() {
  steppers::MotionConfig cfg = steppers::config();
  cfg.vmax_el_deg_s = g_home_el_spd;
  steppers::applyConfig(cfg);
  steppers::startJog(1 << 2 /*DOWN*/, 1.0f);
}

}  // namespace

void begin() {
  g_phase = Phase::Idle;
  g_homed = false;
  g_err[0] = 0;
}

void tick() {
  // Caller must sample limits once before tick (do not re-sample here — clears edges).
  if (g_phase == Phase::Idle || g_phase == Phase::Done || g_phase == Phase::Error) return;

  if (limits::elMaxActive() &&
      (g_phase == Phase::ElSeekMin || g_phase == Phase::CalElToMax || g_phase == Phase::CalElSeekMin)) {
    // During el-up cal, max is the target; only abort if seeking min.
    if (g_phase != Phase::CalElToMax) {
      setErr("el_max_during_home");
      return;
    }
  }

  switch (g_phase) {
    case Phase::AzSeekReed:
    case Phase::AzUnwind: {
      if (timedOut(kHomeTimeoutAzMs)) {
        setErr("az_home_timeout");
        return;
      }
      if (limits::reedRising() || (limits::reedActive() && !steppers::azRunning())) {
        steppers::stop();
        steppers::setAzSteps(0);
        enter(Phase::ElSeekMin);
        driveElTowardMin();
      } else if (!steppers::azRunning()) {
        driveAzTowardReed();
      }
      break;
    }
    case Phase::ElSeekMin: {
      if (timedOut(kHomeTimeoutElMs)) {
        setErr("el_home_timeout");
        return;
      }
      if (limits::elMinActive()) {
        steppers::stop();
        steppers::setElSteps(0);
        g_homed = true;
        enter(Phase::Done);
        logbuf::println("home complete");
      } else if (!steppers::elRunning()) {
        driveElTowardMin();
      }
      if (limits::elMaxActive()) {
        setErr("el_max_while_seeking_min");
      }
      break;
    }
    case Phase::CalAzSeekFirst: {
      // Approach reed from the left so we know where we are, then leave to the right.
      if (timedOut(kHomeTimeoutAzMs)) {
        setErr("cal_az_timeout");
        return;
      }
      if (limits::reedActive()) {
        steppers::stop();
        g_cal_az_marked = false;
        g_cal_az_cleared = false;
        enter(Phase::CalAzLeave);
        driveAzRightCal();
      } else if (!steppers::azRunning()) {
        driveAzLeftCal();
      }
      break;
    }
    case Phase::CalAzLeave: {
      // Clear the reed zone while rotating right before arming the next rising edge.
      if (timedOut(kCalAzLeaveTimeoutMs)) {
        setErr("cal_az_leave_timeout");
        return;
      }
      if (!limits::reedActive()) {
        g_cal_az_cleared = true;
        enter(Phase::CalAzSeekSecond);
        driveAzRightCal();
      } else if (!steppers::azRunning()) {
        driveAzRightCal();
      }
      break;
    }
    case Phase::CalAzSeekSecond: {
      // While rotating right: first reed hit marks start; after clearing, second hit = 360°.
      if (timedOut(kHomeTimeoutAzMs)) {
        setErr("cal_az_second_timeout");
        return;
      }
      if (!limits::reedActive()) {
        g_cal_az_cleared = true;
      }

      if (g_cal_az_cleared && limits::reedActive()) {
        if (!g_cal_az_marked) {
          // First CW rising edge — start of the 360° measure.
          steppers::setAzSteps(0);
          g_cal_az_start = 0;
          g_cal_az_marked = true;
          g_cal_az_cleared = false;
          enter(Phase::CalAzLeave);
          driveAzRightCal();
          logbuf::println("cal az: first reed (CW) marked");
        } else {
          // Second CW rising edge — one full revolution.
          steppers::stop();
          const int32_t steps = steppers::azSteps() - g_cal_az_start;
          const int32_t absSteps = steps < 0 ? -steps : steps;
          if (absSteps < 100) {
            setErr("cal_az_too_few_steps");
            return;
          }
          g_cal_az_spd_result = static_cast<float>(absSteps) / 360.0f;
          g_cal_az_done = true;
          steppers::setAzSteps(0);
          enter(Phase::Done);
          logbuf::printf("cal az: steps=%ld steps/deg=%.3f\n", static_cast<long>(absSteps),
                         static_cast<double>(g_cal_az_spd_result));
        }
      } else if (!steppers::azRunning()) {
        driveAzRightCal();
      }
      break;
    }
    case Phase::CalElSeekMin: {
      if (timedOut(kHomeTimeoutElMs)) {
        setErr("cal_el_min_timeout");
        return;
      }
      if (limits::elMinActive()) {
        steppers::stop();
        steppers::setElSteps(0);
        enter(Phase::CalElToMax);
        steppers::MotionConfig cfg = steppers::config();
        cfg.vmax_el_deg_s = g_home_el_spd;
        steppers::applyConfig(cfg);
        steppers::startJog(1 << 1 /*UP*/, 1.0f);
      } else if (!steppers::elRunning()) {
        driveElTowardMin();
      }
      break;
    }
    case Phase::CalElToMax: {
      if (timedOut(kHomeTimeoutElMs)) {
        setErr("cal_el_max_timeout");
        return;
      }
      if (limits::elMaxActive()) {
        steppers::stop();
        const int32_t steps = steppers::elSteps();
        const int32_t absSteps = steps < 0 ? -steps : steps;
        if (absSteps < 50) {
          setErr("cal_el_too_few_steps");
          return;
        }
        g_cal_el_spd_result = static_cast<float>(absSteps) / 90.0f;
        g_cal_el_done = true;
        steppers::setElSteps(absSteps);  // at ~90°
        enter(Phase::Done);
        logbuf::printf("cal el: steps/deg=%.3f\n", static_cast<double>(g_cal_el_spd_result));
      } else if (!steppers::elRunning()) {
        steppers::startJog(1 << 1, 1.0f);
      }
      break;
    }
    default:
      break;
  }
}

bool busy() {
  return g_phase != Phase::Idle && g_phase != Phase::Done && g_phase != Phase::Error;
}

bool isHomed() { return g_homed; }
void setHomed(bool v) { g_homed = v; }
Phase phase() { return g_phase; }

const char* phaseName() {
  switch (g_phase) {
    case Phase::Idle:
      return "idle";
    case Phase::AzSeekReed:
      return "az_seek_reed";
    case Phase::AzUnwind:
      return "az_unwind";
    case Phase::ElSeekMin:
      return "el_seek_min";
    case Phase::CalAzSeekFirst:
      return "cal_az_first";
    case Phase::CalAzLeave:
      return "cal_az_leave";
    case Phase::CalAzSeekSecond:
      return "cal_az_second";
    case Phase::CalElSeekMin:
      return "cal_el_min";
    case Phase::CalElToMax:
      return "cal_el_max";
    case Phase::Done:
      return "done";
    case Phase::Error:
      return "error";
  }
  return "?";
}

const char* lastError() { return g_err; }

bool startHome(float homeSpeedAzDegS, float homeSpeedElDegS) {
  if (busy()) return false;
  g_err[0] = 0;
  g_homed = false;
  g_home_az_spd = homeSpeedAzDegS > 0.1f ? homeSpeedAzDegS : kHomeSpeedAzDegPerSecDefault;
  g_home_el_spd = homeSpeedElDegS > 0.1f ? homeSpeedElDegS : kHomeSpeedElDegPerSecDefault;
  steppers::clearStall();
  steppers::stop();
  steppers::setDriversEnabled(true);

  // If NVS suggests we are past reed / multi-turn positive, unwind left (same direction).
  enter(Phase::AzUnwind);
  driveAzTowardReed();
  return true;
}

bool startCalAz(float homeSpeedAzDegS) {
  if (busy()) return false;
  g_err[0] = 0;
  g_cal_az_done = false;
  g_cal_az_marked = false;
  g_cal_az_cleared = false;
  g_cal_az_start = 0;
  g_cal_az_spd = homeSpeedAzDegS > 0.1f ? homeSpeedAzDegS : kHomeSpeedAzDegPerSecDefault;
  steppers::clearStall();
  steppers::stop();
  steppers::setDriversEnabled(true);
  enter(Phase::CalAzSeekFirst);
  driveAzLeftCal();
  return true;
}

bool startCalEl(float homeSpeedElDegS) {
  if (busy()) return false;
  g_err[0] = 0;
  g_cal_el_done = false;
  g_home_el_spd = homeSpeedElDegS > 0.1f ? homeSpeedElDegS : kHomeSpeedElDegPerSecDefault;
  steppers::clearStall();
  steppers::stop();
  steppers::setDriversEnabled(true);
  enter(Phase::CalElSeekMin);
  return true;
}

void abort() {
  steppers::stop();
  g_phase = Phase::Idle;
}

float lastCalAzStepsPerDeg() { return g_cal_az_spd_result; }
float lastCalElStepsPerDeg() { return g_cal_el_spd_result; }
bool calAzComplete() { return g_cal_az_done; }
bool calElComplete() { return g_cal_el_done; }

void clearCalFlags() {
  g_cal_az_done = false;
  g_cal_el_done = false;
}

}  // namespace home
