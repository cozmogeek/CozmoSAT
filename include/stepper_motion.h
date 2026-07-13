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
  uint16_t irun_ma = 800;
  uint16_t ihold_ma = 400;
};

bool begin();
void applyConfig(const MotionConfig& cfg);
const MotionConfig& config();

void setDriversEnabled(bool enabled);
bool driversEnabled();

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

void stop();
bool isRunning();
bool azRunning();
bool elRunning();

// Absolute user-space targets (−270…270 / 0…90).
void moveToUser(float azDeg, float elDeg);

// Continuous jog: dir bits match Hamlib ROT_MOVE_* style.
void startJog(int dirBits, float speedScale01to1);
void stopJog();

// Relative test move (works before home). Respects soft e-stop only via caller.
void testJogRelative(bool axisAz, int dirSign, float deg);

// Poll StallGuard / DIAG while moving; returns true if a stall latched.
bool pollStall();
void clearStall();
bool stalled();
bool azStalled();
bool elStalled();

void forceStopOnElMax();

}  // namespace steppers
