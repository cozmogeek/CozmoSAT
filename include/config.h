#pragma once

#include <Arduino.h>

// --- WiFi: set in platformio.ini build_flags or edit here ---
#ifndef WIFI_SSID
#define WIFI_SSID ""
#endif
#ifndef WIFI_PASS
#define WIFI_PASS ""
#endif

// TCP listen port (Hamlib rotctld default)
static constexpr uint16_t kRotctldPort = 4533;

// RS485 UART
static constexpr uint32_t kRsSerialPortNum = 1;
// RS485 UART pins (adjust to your wiring)
static constexpr int kRs485RxPin  = RX_PIN;
static constexpr int kRs485TxPin  = TX_PIN;
// If your RS485 transceiver is auto-direction (no DE/RE pin exposed), set this true.
static constexpr bool kRs485AutoDirection = AUTO_DIRECTION;
// RS485 mutex lock timeout. Never block tasks forever on the bus.
// Must be > (worst-case) Pelco position query time (~2 * kPelcoQueryTimeoutMs).
static constexpr uint32_t kRs485MutexTimeoutMs = 300;
// Direction control pin (only used when kRs485AutoDirection == false).
// ESP32 Arduino pin numbers are GPIO numbers; avoid Dn board aliases on ESP32-C3.
static constexpr int kRs485DeRePin = 5; // HIGH = transmit (MAX485 DE+RE)
static constexpr uint32_t kRs485Baud = 2400; // common for Pelco-D/P

enum class PelcoProtocol : uint8_t { D, P };

// Output protocol on RS485.
static constexpr PelcoProtocol kPelcoProtocol = PelcoProtocol::D;

// Camera address.
// - Pelco-D: 1–255
// - Pelco-P: 1–32 (wire value is address-1)
static constexpr uint8_t kPelcoAddress = 1;

// If true, `p` / `\get_pos` will query the PTZ over RS485 (Pelco-D) for pan/tilt
// position instead of returning the controller's internal estimate.
static constexpr bool kPelcoQueryPositionOverRs485 = true;
static constexpr uint32_t kPelcoQueryTimeoutMs = 80;
static constexpr uint16_t kPelcoAngleScale = 100; // 0.01° resolution -> 100 counts/degree
// Some Pelco-D PTZs report positive tilt counts as "down". Set false if positive
// Pelco tilt counts correspond to positive el_device (before user mapping below).
// Antenna vs camera framing is adjusted with kElevationUser* (NVS / HTTP / defaults).
static constexpr bool kPelcoTiltPositionPositiveIsDown = false;

// User-space elevation: el_user = scale * el_device + offset_deg (defaults; overridden by NVS).
// el_device = signed Pelco tilt degrees after kPelcoTiltPositionPositiveIsDown.
// User elevation span (UI / HTTP / park): 0° = horizon, 90° = zenith (Hamlib-style dial).
static constexpr float kElevationUserScaleDefault = -1.0f;
// With scale=-1: el_user = -el_device + offset → device 90° reads as user 0° (typical PTZ).
static constexpr float kElevationUserOffsetDegDefault = 90.0f;
static constexpr float kElevationMinDegDefault = 0.0f;
static constexpr float kElevationMaxDegDefault = 90.0f;

// Open-loop estimated rates (deg/s) — calibrate against your hardware
static constexpr float kAzRateDegPerSec = 12.0f;
static constexpr float kElRateDegPerSec = 8.0f;

// Control loop
static constexpr uint32_t kControlPeriodMs = 100;
static constexpr float kAngleEpsilonDeg = 0.5f;
// While jogging (velocity moves), re-sync open-loop az/el from Pelco this often (0 = never).
static constexpr uint32_t kJogPositionQueryPeriodMs = 150;
// Tracking: consecutive RS485 position query failures before failsafe stop (100ms cadence → ~4s).
static constexpr uint32_t kTrackQueryFailLimit = 40;

// Azimuth end-stops (runtime/NVS). If enabled, absolute tracking will avoid wrapping through 0°
// by constraining motion to [az_min, az_max] in 0..360 user degrees.
static constexpr bool kAzimuthEndstopsDefault = true;
static constexpr float kAzimuthMinDegDefault = 5.0f;
static constexpr float kAzimuthMaxDegDefault = 355.0f;
// Many Pelco-D heads report pan 180° opposite antenna north; flip on read into internal az.
static constexpr bool kAzimuthPanInvert180Default = true;

// Pelco pan/tilt speed 0–63
static constexpr uint8_t kMaxPanTiltSpeed = 40;

// Hamlib NET rotctl: \dump_state (see netrotctl.c / rot_set_position range checks).
// Elevation on the rotctl TCP port is standard Hamlib: 0..90° (above horizon).
// It is linearly mapped to/from user (antenna) elevation [el_min, el_max] in NVS.
static constexpr int kHamlibDumpStateModel = 2;
static constexpr double kDumpStateMinAz = 0.0;
static constexpr double kDumpStateMaxAz = 360.0;
static constexpr float kRotctlHamlibElMinDeg = 0.0f;
static constexpr float kRotctlHamlibElMaxDeg = 90.0f;

static constexpr float kParkAzimuth = 0.0f;
// Default park elevation in **user** (antenna) degrees; overridden by NVS `park_el` after first save.
static constexpr float kParkElevation = 0.0f;

static constexpr const char kRotctlGetInfoModel[] = "PTS-3050DZ ESP32";
