#pragma once

#include <Arduino.h>

// --- WiFi: set in platformio.ini build_flags or edit here ---
#ifndef WIFI_SSID
#define WIFI_SSID ""
#endif
#ifndef WIFI_PASS
#define WIFI_PASS ""
#endif

// Boot wait, then background reconnect if the AP drops (yard / weak signal).
static constexpr uint32_t kWifiConnectTimeoutMs = 20000;
static constexpr uint32_t kWifiReconnectIntervalMs = 15000;

// ArduinoOTA (PlatformIO wireless upload)
#ifndef OTA_HOSTNAME
#define OTA_HOSTNAME "cozmosat-rotator"
#endif
#ifndef OTA_PASSWORD
#define OTA_PASSWORD ""
#endif

// NTP wall clock (set after WiFi connects). Used for event timestamps.
// Default: America/Los_Angeles (PST/PDT). Override with build_flags if needed.
#ifndef NTP_TZ
#define NTP_TZ "PST8PDT,M3.2.0/2,M11.1.0/2"
#endif
#ifndef NTP_SERVER1
#define NTP_SERVER1 "pool.ntp.org"
#endif
#ifndef NTP_SERVER2
#define NTP_SERVER2 "time.nist.gov"
#endif

// TCP listen port (Hamlib rotctld default)
static constexpr uint16_t kRotctldPort = 4533;

// CozmoSAT Rotator v1.00 — ESP32-S3-WROOM-1U-N16 (override in platformio.ini).
#ifndef AZ_STEP_PIN
#define AZ_STEP_PIN 42
#endif
#ifndef AZ_DIR_PIN
#define AZ_DIR_PIN 41
#endif
#ifndef AZ_EN_PIN
#define AZ_EN_PIN 1
#endif
#ifndef AZ_UART_TX_PIN
#define AZ_UART_TX_PIN 2
#endif
#ifndef AZ_UART_RX_PIN
#define AZ_UART_RX_PIN 44
#endif
#ifndef AZ_DIAG_PIN
#define AZ_DIAG_PIN 12
#endif
#ifndef AZ_REED_PIN
#define AZ_REED_PIN 9
#endif
#ifndef EL_STEP_PIN
#define EL_STEP_PIN 37
#endif
#ifndef EL_DIR_PIN
#define EL_DIR_PIN 38
#endif
#ifndef EL_EN_PIN
#define EL_EN_PIN 39
#endif
#ifndef EL_UART_TX_PIN
#define EL_UART_TX_PIN 36
#endif
#ifndef EL_UART_RX_PIN
#define EL_UART_RX_PIN 35
#endif
#ifndef EL_DIAG_PIN
#define EL_DIAG_PIN 40
#endif
#ifndef EL_MIN_PIN
#define EL_MIN_PIN 11
#endif
#ifndef EL_MAX_PIN
#define EL_MAX_PIN 10
#endif
#ifndef EXP_IO1_PIN
#define EXP_IO1_PIN 4
#endif
#ifndef EXP_IO2_PIN
#define EXP_IO2_PIN 5
#endif
#ifndef EXP_IO3_PIN
#define EXP_IO3_PIN 6
#endif
#ifndef EXP_IO4_PIN
#define EXP_IO4_PIN 7
#endif
#ifndef EXP_IO5_PIN
#define EXP_IO5_PIN 15
#endif
#ifndef EXP_IO6_PIN
#define EXP_IO6_PIN 16
#endif

static constexpr int kAzStepPin = AZ_STEP_PIN;
static constexpr int kAzDirPin = AZ_DIR_PIN;
static constexpr int kAzEnPin = AZ_EN_PIN;
static constexpr int kAzUartTxPin = AZ_UART_TX_PIN;
static constexpr int kAzUartRxPin = AZ_UART_RX_PIN;
static constexpr int kAzDiagPin = AZ_DIAG_PIN;
static constexpr int kAzReedPin = AZ_REED_PIN;
static constexpr int kElStepPin = EL_STEP_PIN;
static constexpr int kElDirPin = EL_DIR_PIN;
static constexpr int kElEnPin = EL_EN_PIN;
static constexpr int kElUartTxPin = EL_UART_TX_PIN;
static constexpr int kElUartRxPin = EL_UART_RX_PIN;
static constexpr int kElDiagPin = EL_DIAG_PIN;
static constexpr int kElMinPin = EL_MIN_PIN;
static constexpr int kElMaxPin = EL_MAX_PIN;

// Dedicated UART per TMC2209, so both chips use the same slave address
// (MS1/MS2 low → 0).
static constexpr uint32_t kTmcUartBaud = 115200;
#ifndef TMC_UART_ADDRESS
#define TMC_UART_ADDRESS 0
#endif
static constexpr uint8_t kTmcUartAddress = TMC_UART_ADDRESS;
static constexpr float kTmcRsenseOhm = 0.11f;
// RMS current once UART is live (hardware pot/jumper defaults are ignored).
// Raise further in the UI if it still stalls under load; stay within your motor rating.
static constexpr uint16_t kTmcRunCurrentMaDefault = 1200;
static constexpr uint16_t kTmcHoldCurrentMaDefault = 600;
static constexpr uint16_t kTmcMicrosteps = 16;  // 1/16
// spreadCycle = more torque, more chopping RFI; stealthChop = smoother PWM, usually
// less hash into a nearby antenna. UART GCONF.en_spreadCycle (OR'd with the SPREAD pin
// if that pin is tied high on the module).
static constexpr bool kTmcUseSpreadCycleDefault = true;
// CHOPCONF.toff: 0 = driver disable; 1–15 = off time (NCLK = 12+32*TOFF).
static constexpr uint8_t kTmcToffMin = 1;
static constexpr uint8_t kTmcToffMax = 15;
static constexpr uint8_t kTmcToffDefault = 4;
// CHOPCONF.tbl comparator blank time: 16, 24, 36, or 54 clocks (TMCStepper blank_time()).
static constexpr uint8_t kTmcTblDefault = 24;
// CHOPCONF.hstrt 0–7 (adds 1…8 to hysteresis); hend 0–15 (−3…+12).
static constexpr uint8_t kTmcHstrtMin = 0;
static constexpr uint8_t kTmcHstrtMax = 7;
static constexpr uint8_t kTmcHstrtDefault = 5;
static constexpr uint8_t kTmcHendMin = 0;
static constexpr uint8_t kTmcHendMax = 15;
static constexpr uint8_t kTmcHendDefault = 0;

// Active-low enable on typical TMC2209 breakouts.
static constexpr bool kStepperEnActiveLow = true;

// Limit / reed sense with INPUT_PULLUP and switch-to-GND:
// - Reed is NO: closes to GND when magnet present → active LOW.
// - El limits are NC: open at the stop → pin pulled HIGH when tripped → active HIGH.
static constexpr bool kReedActiveLow = true;
static constexpr bool kElMinActiveLow = false;
static constexpr bool kElMaxActiveLow = false;

// User azimuth: signed degrees, 0 = north, ±270 travel window (540° total).
// Enforced as a hard stop on all motor motion (no physical az endstops).
static constexpr float kAzUserMinDeg = -270.0f;
static constexpr float kAzUserMaxDeg = 270.0f;
static constexpr float kElUserMinDeg = 0.0f;
static constexpr float kElUserMaxDeg = 90.0f;

// Defaults until NVS calibration (steps at 1/4 microstepping).
static constexpr float kAzStepsPerDegDefault = 100.0f;
static constexpr float kElStepsPerDegDefault = 100.0f;
static constexpr float kAzNorthOffsetDegDefault = 0.0f;

static constexpr float kMaxSpeedAzDegPerSecDefault = 12.0f;
static constexpr float kMaxSpeedElDegPerSecDefault = 8.0f;
static constexpr float kAccelAzDegPerSec2Default = 40.0f;
static constexpr float kAccelElDegPerSec2Default = 30.0f;
static constexpr float kHomeSpeedAzDegPerSecDefault = 4.0f;
static constexpr float kHomeSpeedElDegPerSecDefault = 3.0f;
static constexpr float kTestJogDegDefault = 5.0f;
// One full turn to untwist coax. Ignores the ±270 travel limit; software az follows the motor.
static constexpr float kAzForceUnwindDeg = 360.0f;
// Manual az override may go well past ±270 to fix a multi-turn wrap mismatch.
static constexpr float kAzOverrideMinDeg = -1440.0f;
static constexpr float kAzOverrideMaxDeg = 1440.0f;

static constexpr uint32_t kControlPeriodMs = 20;
// "Command is ~0°" / park-el-is-zero — not the tracking deadband.
static constexpr float kAngleEpsilonDeg = 0.25f;
// Ignore idle gotos (and treat a move as arrived) when both axes are this close.
static constexpr float kGotoDeadbandDegDefault = 0.5f;
static constexpr float kGotoDeadbandDegMin = 0.05f;
static constexpr float kGotoDeadbandDegMax = 10.0f;
static constexpr uint32_t kAzPosSavePeriodMs = 10000;

// Homing/cal timeouts. Az may need a full 540° unwind at slow home speed.
static constexpr uint32_t kHomeTimeoutAzMs = 900000;   // 15 min
static constexpr uint32_t kHomeTimeoutElMs = 180000;   // 3 min
static constexpr uint32_t kCalAzLeaveTimeoutMs = 120000;
// Abort coarse reed seek if we travel farther than this without finding it
// (prevents multi-turn cable wrap from a wrong-direction search).
static constexpr float kAzHomeMaxSeekDeg = 400.0f;
// Log a WARN if software az/el disagrees with the home sensor by more than this.
static constexpr float kHomePositionErrorLogDeg = 1.0f;
// Elevation home: crawl within this many software degrees of expected 0°.
static constexpr float kElHomeSlowApproachDeg = 8.0f;
// Final approach (az reed re-hit / el near 0°) runs at this fraction of home speed.
static constexpr float kHomeSlowSpeedScale = 0.5f;

static constexpr bool kHomeOnBootDefault = false;
// When true, Goto ~0°,0° (Hamlib P / web) homes az reed then el min before finishing.
// Cancelled immediately if any other az/el target or jog arrives.
static constexpr bool kRezeroOnZeroZeroDefault = true;
static constexpr bool kAzDirInvertDefault = false;
static constexpr bool kElDirInvertDefault = false;
// After motion stops, drop both ENN pins (same coil-off as e-stop). Off by default so a
// non-self-locking elevation axis keeps hold current. Opt in from the UI.
static constexpr bool kIdleDisableDriversDefault = false;
static constexpr uint32_t kIdleDisableDelayMs = 400;

// StallGuard threshold 0 = disabled. On TMC2209, higher SGTHRS = more sensitive (0–255).
// Start low (~10–40) and increase until real stalls trip; then back off slightly.
// StallGuard is not polled during home/cal (home speeds make SG_RESULT unusable).
static constexpr int kStallGuardThAzDefault = 0;
static constexpr int kStallGuardThElDefault = 0;
// DIAG pins are optional. Leave unwired only if StallGuard is off in the UI.
static constexpr bool kStallUseDiagPins = true;
// Ignore StallGuard until motion has been running this long (SG invalid during accel start).
static constexpr uint32_t kStallArmDelayMs = 400;
// Require this many consecutive stall samples before latching (20 ms control loop → ~100 ms).
static constexpr uint8_t kStallConfirmSamples = 5;

// Hamlib NET rotctl
static constexpr int kHamlibDumpStateModel = 2;
static constexpr double kDumpStateMinAz = static_cast<double>(kAzUserMinDeg);
static constexpr double kDumpStateMaxAz = static_cast<double>(kAzUserMaxDeg);
static constexpr float kRotctlHamlibElMinDeg = 0.0f;
static constexpr float kRotctlHamlibElMaxDeg = 90.0f;

static constexpr float kParkAzimuth = 0.0f;
static constexpr float kParkElevation = 0.0f;

static constexpr const char kRotctlGetInfoModel[] = "CozmoSAT Rotator";
