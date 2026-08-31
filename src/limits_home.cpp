#include "limits_home.h"

#include <Arduino.h>
#include <cmath>
#include <cstring>

#include "config.h"
#include "event_log.h"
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
bool g_el_only_home = false;
bool g_az_only_home = false;
bool g_az_home_done = false;
bool g_el_home_done = false;
bool g_el_slow_logged = false;
bool g_slow_az_left_approach = false;
bool g_az_slow_edge_armed = false;  // ignore reed until firmly clear and moving left
bool g_az_seek_reversed = false;    // one reverse if coarse seek misses the reed
uint8_t g_az_clear_inactive_count = 0;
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
int32_t g_az_seek_start_steps = 0;
// Software estimate at the home sensor, captured immediately before zeroing.
bool g_az_thought_valid = false;
bool g_el_thought_valid = false;
float g_az_thought_deg = 0.0f;
float g_el_thought_deg = 0.0f;

static void resetHomeThoughts() {
  g_az_thought_valid = false;
  g_el_thought_valid = false;
  g_az_thought_deg = 0.0f;
  g_el_thought_deg = 0.0f;
}

static void maybeLogHomePositionError() {
  const bool az_off =
      g_az_thought_valid && fabsf(g_az_thought_deg) > kHomePositionErrorLogDeg;
  const bool el_off =
      g_el_thought_valid && fabsf(g_el_thought_deg) > kHomePositionErrorLogDeg;
  if (!az_off && !el_off) return;

  if (g_az_thought_valid && g_el_thought_valid) {
    events::addf("WARN", "home: thought az=%.2f deg at reed, el=%.2f deg at min endstop (actual 0)",
                 static_cast<double>(g_az_thought_deg), static_cast<double>(g_el_thought_deg));
  } else if (g_az_thought_valid) {
    events::addf("WARN", "az home: thought az=%.2f deg at reed (actual 0)",
                 static_cast<double>(g_az_thought_deg));
  } else {
    events::addf("WARN", "el home: thought el=%.2f deg at min endstop (actual 0)",
                 static_cast<double>(g_el_thought_deg));
  }
}

static void driveAzRightCal() {
  steppers::startJogAtDegPerSec(1 << 4 /*RIGHT*/, g_cal_az_spd, g_home_el_spd);
}

static void driveAzLeftCal() {
  steppers::startJogAtDegPerSec(1 << 3 /*LEFT*/, g_cal_az_spd, g_home_el_spd);
}

static void setErr(const char* msg) {
  strncpy(g_err, msg, sizeof(g_err) - 1);
  g_err[sizeof(g_err) - 1] = 0;
  g_phase = Phase::Error;
  steppers::forceStop();
  logbuf::printf("home error: %s\n", msg);
}

static void enter(Phase p) {
  g_phase = p;
  g_phase_started_ms = millis();
  if (p == Phase::ElSeekMin) g_el_slow_logged = false;
  logbuf::printf("home phase: %s\n", phaseName());
}

static bool timedOut(uint32_t limitMs) { return (millis() - g_phase_started_ms) > limitMs; }

static bool azSeekTravelExceeded() {
  const float spd = steppers::config().az_steps_per_deg;
  if (spd < 0.1f) return false;
  const int32_t delta = steppers::azSteps() - g_az_seek_start_steps;
  const int32_t abs_delta = delta < 0 ? -delta : delta;
  return abs_delta > static_cast<int32_t>(kAzHomeMaxSeekDeg * spd);
}

static void driveAzTowardReed() {
  // Left / CCW seeks reed per plan ("hit reed rotating left").
  const float spd = g_slow_az_left_approach ? fmaxf(0.1f, g_home_az_spd * kHomeSlowSpeedScale) : g_home_az_spd;
  steppers::startJogAtDegPerSec(1 << 3 /*LEFT*/, spd, g_home_el_spd);
}

static void driveAzRightHome() {
  steppers::startJogAtDegPerSec(1 << 4 /*RIGHT*/, g_home_az_spd, g_home_el_spd);
}

static float elHomeSpeedDegS() {
  // Near (or past) the software 0° estimate, creep so a slightly-lost
  // position does not slam the min endstop at full home speed.
  if (steppers::userElDeg() <= kElHomeSlowApproachDeg) {
    return fmaxf(0.1f, g_home_el_spd * kHomeSlowSpeedScale);
  }
  return g_home_el_spd;
}

static void driveElTowardMin() {
  steppers::startJogAtDegPerSec(1 << 2 /*DOWN*/, g_home_az_spd, elHomeSpeedDegS());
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

  switch (g_phase) {
    case Phase::AzSeekReedLeft: {
      if (timedOut(kHomeTimeoutAzMs)) {
        setErr("az_home_timeout");
        return;
      }
      if (steppers::azAtMin()) {
        if (!g_slow_az_left_approach && !g_az_seek_reversed) {
          g_az_seek_reversed = true;
          steppers::forceStop();
          g_az_seek_start_steps = steppers::azSteps();
          enter(Phase::AzSeekReedRight);
          driveAzRightHome();
          logbuf::println("home: hit −270 travel limit; reversing right");
          return;
        }
        setErr("az_travel_limit");
        return;
      }
      if (!g_slow_az_left_approach && azSeekTravelExceeded()) {
        if (!g_az_seek_reversed) {
          g_az_seek_reversed = true;
          steppers::forceStop();
          g_az_seek_start_steps = steppers::azSteps();
          enter(Phase::AzSeekReedRight);
          driveAzRightHome();
          logbuf::println("home: left seek missed reed; reversing right");
          return;
        }
        setErr("az_home_seek_too_far");
        return;
      }
      if (g_slow_az_left_approach) {
        // Final zero always approaches from the right while rotating left, so both
        // sides of the switch zone produce the same edge. Arm only after the reed
        // has been seen inactive while moving, then latch on rising.
        if (!g_az_slow_edge_armed) {
          if (!limits::reedActive() && steppers::azRunning()) {
            g_az_slow_edge_armed = true;
          } else if (!steppers::azRunning()) {
            driveAzTowardReed();
          }
        } else if (limits::reedRising()) {
          g_az_thought_deg = steppers::azMechDeg();
          g_az_thought_valid = true;
          steppers::forceStop();
          steppers::setAzSteps(0);
          g_az_home_done = true;
          if (g_az_only_home) {
            maybeLogHomePositionError();
            enter(Phase::Done);
            logbuf::println("azimuth home complete: reed = 0 deg (left-edge approach)");
          } else {
            enter(Phase::ElSeekMin);
            driveElTowardMin();
          }
        } else if (!steppers::azRunning()) {
          driveAzTowardReed();
        }
      } else if (limits::reedRising() || (limits::reedActive() && !steppers::azRunning())) {
        // First hit from a positive position: pass through to the right until
        // the reed clears, then reapproach left for a repeatable edge.
        steppers::forceStop();
        g_az_seek_start_steps = steppers::azSteps();
        g_az_clear_inactive_count = 0;
        enter(Phase::AzClearReedRight);
        driveAzRightHome();
      } else if (!steppers::azRunning()) {
        driveAzTowardReed();
      }
      break;
    }
    case Phase::AzSeekReedRight: {
      if (timedOut(kHomeTimeoutAzMs)) {
        setErr("az_home_right_timeout");
        return;
      }
      if (steppers::azAtMax()) {
        if (!g_az_seek_reversed) {
          g_az_seek_reversed = true;
          steppers::forceStop();
          g_az_seek_start_steps = steppers::azSteps();
          enter(Phase::AzSeekReedLeft);
          driveAzTowardReed();
          logbuf::println("home: hit +270 travel limit; reversing left");
          return;
        }
        setErr("az_travel_limit");
        return;
      }
      if (azSeekTravelExceeded()) {
        if (!g_az_seek_reversed) {
          g_az_seek_reversed = true;
          steppers::forceStop();
          g_az_seek_start_steps = steppers::azSteps();
          enter(Phase::AzSeekReedLeft);
          driveAzTowardReed();
          logbuf::println("home: right seek missed reed; reversing left");
          return;
        }
        setErr("az_home_seek_too_far");
        return;
      }
      // From the negative side: enter the reed zone while rotating right, then
      // keep going until it clears so the final left approach uses the same edge.
      if (limits::reedActive()) {
        g_az_seek_start_steps = steppers::azSteps();
        g_az_clear_inactive_count = 0;
        enter(Phase::AzClearReedRight);
      }
      if (!steppers::azRunning()) driveAzRightHome();
      break;
    }
    case Phase::AzClearReedRight: {
      if (timedOut(kHomeTimeoutAzMs)) {
        setErr("az_home_clear_timeout");
        return;
      }
      if (steppers::azAtMax()) {
        setErr("az_travel_limit");
        return;
      }
      if (!limits::reedActive()) {
        // Debounce clear so hysteresis/noise cannot reverse mid-zone and zero
        // on the wrong side of the switch.
        if (g_az_clear_inactive_count < 255) ++g_az_clear_inactive_count;
        if (g_az_clear_inactive_count >= 5) {
          steppers::forceStop();
          g_slow_az_left_approach = true;
          g_az_slow_edge_armed = false;
          g_az_seek_start_steps = steppers::azSteps();
          enter(Phase::AzSeekReedLeft);
          driveAzTowardReed();
        }
      } else {
        g_az_clear_inactive_count = 0;
        if (!steppers::azRunning()) driveAzRightHome();
      }
      break;
    }
    case Phase::ElSeekMin: {
      if (timedOut(kHomeTimeoutElMs)) {
        setErr("el_home_timeout");
        return;
      }
      if (limits::elMinActive()) {
        g_el_thought_deg = steppers::userElDeg();
        g_el_thought_valid = true;
        steppers::forceStop();
        steppers::setElSteps(0);
        g_el_home_done = true;
        if (!g_el_only_home) g_homed = true;
        maybeLogHomePositionError();
        enter(Phase::Done);
        logbuf::println(g_el_only_home ? "elevation home complete: min endstop = 0 deg" : "home complete");
      } else {
        const float el = steppers::userElDeg();
        if (el <= kElHomeSlowApproachDeg && !g_el_slow_logged) {
          g_el_slow_logged = true;
          logbuf::printf("el home: slowing near expected 0 (el=%.2f)\n", static_cast<double>(el));
        }
        // Refresh each tick so speed drops when we enter the approach window.
        driveElTowardMin();
      }
      break;
    }
    case Phase::CalAzSeekFirst: {
      // Approach reed from the left so we know where we are, then leave to the right.
      if (timedOut(kHomeTimeoutAzMs)) {
        setErr("cal_az_timeout");
        return;
      }
      if (steppers::azAtMin()) {
        setErr("az_travel_limit");
        return;
      }
      if (limits::reedActive()) {
        steppers::forceStop();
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
      if (steppers::azAtMax()) {
        setErr("az_travel_limit");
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
      if (steppers::azAtMax()) {
        setErr("az_travel_limit");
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
          steppers::forceStop();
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
        steppers::forceStop();
        steppers::setElSteps(0);
        enter(Phase::CalElToMax);
        steppers::startJogAtDegPerSec(1 << 1 /*UP*/, g_home_az_spd, g_home_el_spd);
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
        steppers::forceStop();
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
        steppers::startJogAtDegPerSec(1 << 1 /*UP*/, g_home_az_spd, g_home_el_spd);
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
    case Phase::AzSeekReedLeft:
      return "az_seek_reed_left";
    case Phase::AzSeekReedRight:
      return "az_seek_reed_right";
    case Phase::AzClearReedRight:
      return "az_clear_reed_right";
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
  g_el_only_home = false;
  g_az_only_home = false;
  g_az_home_done = false;
  g_el_home_done = false;
  resetHomeThoughts();
  g_slow_az_left_approach = false;
  g_az_slow_edge_armed = false;
  g_az_clear_inactive_count = 0;
  g_az_seek_reversed = false;
  g_home_az_spd = homeSpeedAzDegS > 0.1f ? homeSpeedAzDegS : kHomeSpeedAzDegPerSecDefault;
  g_home_el_spd = homeSpeedElDegS > 0.1f ? homeSpeedElDegS : kHomeSpeedElDegPerSecDefault;
  steppers::clearStall();
  steppers::forceStop();
  steppers::setDriversEnabled(true);

  // Direction is relative to the reed (mechanical 0), not user/north az.
  // Negative mech → rotate right toward the reed; positive/zero → rotate left.
  const float mech = steppers::azMechDeg();
  g_az_seek_start_steps = steppers::azSteps();
  logbuf::printf("home az: mech=%.2f user=%.2f steps=%ld\n", static_cast<double>(mech),
                 static_cast<double>(steppers::userAzDeg()), static_cast<long>(g_az_seek_start_steps));
  if (mech < 0.0f) {
    enter(Phase::AzSeekReedRight);
    driveAzRightHome();
  } else {
    enter(Phase::AzSeekReedLeft);
    driveAzTowardReed();
  }
  return true;
}

bool startHomeAz(float homeSpeedAzDegS) {
  if (busy()) return false;
  g_err[0] = 0;
  g_homed = false;
  g_el_only_home = false;
  g_az_only_home = true;
  g_az_home_done = false;
  g_el_home_done = false;
  resetHomeThoughts();
  g_slow_az_left_approach = false;
  g_az_slow_edge_armed = false;
  g_az_clear_inactive_count = 0;
  g_az_seek_reversed = false;
  g_home_az_spd = homeSpeedAzDegS > 0.1f ? homeSpeedAzDegS : kHomeSpeedAzDegPerSecDefault;
  steppers::clearStall();
  steppers::forceStop();
  steppers::setDriversEnabled(true);

  const float mech = steppers::azMechDeg();
  g_az_seek_start_steps = steppers::azSteps();
  logbuf::printf("home az: mech=%.2f user=%.2f steps=%ld\n", static_cast<double>(mech),
                 static_cast<double>(steppers::userAzDeg()), static_cast<long>(g_az_seek_start_steps));
  if (mech < 0.0f) {
    enter(Phase::AzSeekReedRight);
    driveAzRightHome();
  } else {
    enter(Phase::AzSeekReedLeft);
    driveAzTowardReed();
  }
  return true;
}

bool startHomeEl(float homeSpeedElDegS) {
  if (busy()) return false;
  g_err[0] = 0;
  g_el_only_home = true;
  g_az_only_home = false;
  g_el_home_done = false;
  resetHomeThoughts();
  g_home_el_spd = homeSpeedElDegS > 0.1f ? homeSpeedElDegS : kHomeSpeedElDegPerSecDefault;
  steppers::clearStall();
  steppers::forceStop();
  steppers::setDriversEnabled(true);
  enter(Phase::ElSeekMin);
  driveElTowardMin();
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
  steppers::forceStop();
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
  steppers::forceStop();
  steppers::setDriversEnabled(true);
  enter(Phase::CalElSeekMin);
  return true;
}

void abort() {
  steppers::forceStop();
  g_phase = Phase::Idle;
}

float lastCalAzStepsPerDeg() { return g_cal_az_spd_result; }
float lastCalElStepsPerDeg() { return g_cal_el_spd_result; }
bool calAzComplete() { return g_cal_az_done; }
bool calElComplete() { return g_cal_el_done; }
bool azHomeComplete() { return g_az_home_done; }
void clearAzHomeComplete() { g_az_home_done = false; }
bool elHomeComplete() { return g_el_home_done; }
void clearElHomeComplete() { g_el_home_done = false; }

void clearCalFlags() {
  g_cal_az_done = false;
  g_cal_el_done = false;
}

}  // namespace home
