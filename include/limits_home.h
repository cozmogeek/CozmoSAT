#pragma once

#include <cstdint>

namespace limits {

void begin();

bool reedActive();
bool elMinActive();
bool elMaxActive();

// Edge helpers (call from control tick).
bool reedRising();   // became active
bool reedFalling();  // became inactive

void sampleEdges();

}  // namespace limits

namespace home {

enum class Phase : uint8_t {
  Idle = 0,
  AzSeekReedLeft,
  AzSeekReedRight,
  AzClearReedRight,
  ElSeekMin,
  CalAzSeekFirst,
  CalAzLeave,
  CalAzSeekSecond,
  CalElSeekMin,
  CalElToMax,
  Done,
  Error,
};

void begin();
void tick();  // call from control task (~20 ms)

bool busy();
bool isHomed();
void setHomed(bool v);
Phase phase();
const char* phaseName();
const char* lastError();

bool startHome(float homeSpeedAzDegS, float homeSpeedElDegS);
bool startHomeAz(float homeSpeedAzDegS);
bool startHomeEl(float homeSpeedElDegS);
bool startCalAz(float homeSpeedAzDegS);
bool startCalEl(float homeSpeedElDegS);
void abort();

// Set after successful cal (also written by FSM into caller's NVS via callbacks).
float lastCalAzStepsPerDeg();
float lastCalElStepsPerDeg();
bool calAzComplete();
bool calElComplete();
bool azHomeComplete();
void clearAzHomeComplete();
bool elHomeComplete();
void clearElHomeComplete();
void clearCalFlags();

}  // namespace home
