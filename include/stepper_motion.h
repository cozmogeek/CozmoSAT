#pragma once

#include <cstdint>

namespace steppers {

struct MotionConfig {
  float az_steps_per_deg = 100.0f;
  float el_steps_per_deg = 100.0f;
  float az_north_offset_deg = 0.0f;
  float vmax_az_deg_s = 12.0f;
  float vmax_el_deg_s = 8.0f;
  float accel_az_deg_s2 = 40.0f;
  float accel_el_deg_s2 = 30.0f;
  bool az_dir_invert = false;
  bool el_dir_invert = false;
  int sg_th_az = 0;
  int sg_th_el = 0;
  uint16_t irun_ma_az = 1200;
  uint16_t irun_ma_el = 1200;
  uint16_t ihold_ma_az = 600;
  uint16_t ihold_ma_el = 600;
  bool use_spreadcycle_az = true;
  bool use_spreadcycle_el = true;
  uint8_t toff_az = 4;
  uint8_t toff_el = 4;
  uint8_t tbl_az = 24;
  uint8_t tbl_el = 24;
  uint8_t hstrt_az = 5;
  uint8_t hstrt_el = 5;
  uint8_t hend_az = 0;
  uint8_t hend_el = 0;
};

struct DriverCommunication {
  bool ok = false;
  uint8_t test_code = 0xFF;  // 0=ok, 1=bad_reply, 2=no_reply, 0xFF=not_tested
  uint8_t version = 0;
  uint8_t ifcnt = 0;
};

bool begin();
void applyConfig(const MotionConfig& cfg);
const MotionConfig& config();

// Non-moving UART check (STEP/DIR motion does not require UART).
// test_code: 0=ok, 1=bad_reply, 2=no_reply/no UART answer.
void testDriverCommunication();
DriverCommunication azCommunication();
DriverCommunication elCommunication();
const char* communicationText(uint8_t testCode);

// Desired coil enable (both ENN pins). Honored unless hold-off is latched for RFI tests.
void setDriversEnabled(bool enabled);
bool driversEnabled();

// RFI isolate: force both ENN pins off while step/dir pulses still run. Cleared
// by enable or e-stop. Does not stop motion by itself.
void setDriversEnHoldOff(bool hold_off);
bool driversEnHoldOff();

void setAzSteps(int32_t steps);
void setElSteps(int32_t steps);
int32_t azSteps();
int32_t elSteps();

// Mechanical degrees from reed zero (az) / el-min (el).
float azMechDeg();
float elMechDeg();

// User az = mech − north_offset; user el = mech.
float userAzDeg();
float userElDeg();
// Set software az without moving (user degrees → steps). Used for wrap recovery.
void setUserAzDeg(float azDeg);

void stop();       // decelerate to stop using configured acceleration
void forceStop();  // immediate halt (e-stop, endstops, stall, home latch)
bool isRunning();
bool azRunning();
bool elRunning();

// Absolute user-space targets (−270…270 / 0…90).
// el_deg_per_sec_cap: if > 0, cap el axis speed for this move (e.g. home speed toward 0°).
void moveToUser(float azDeg, float elDeg, float el_deg_per_sec_cap = 0.0f);

// Continuous jog: dir bits match Hamlib ROT_MOVE_* style.
void startJog(int dirBits, float speedScale01to1);
// Jog at explicit deg/s without changing the stored MotionConfig vmax.
// Soft ±270 always applies (force-unwind uses testJogRelative with ignore flag).
void startJogAtDegPerSec(int dirBits, float azDegPerSec, float elDegPerSec);
void stopJog();

// Relative test move (works before home). Respects soft e-stop only via caller.
// ignoreAzTravelLimit: force-unwind only — all other az moves stay in ±270.
void testJogRelative(bool axisAz, int dirSign, float deg, bool ignoreAzTravelLimit = false);

// Poll StallGuard / DIAG while moving; returns true if a stall latched.
bool pollStall();
void clearStall();
bool stalled();
bool azStalled();
bool elStalled();

void forceStopOnElMax();
void forceStopOnElMin();
void forceStopAz();

bool azAtMin();
bool azAtMax();
bool azMovingLeft();
bool azMovingRight();

}  // namespace steppers
