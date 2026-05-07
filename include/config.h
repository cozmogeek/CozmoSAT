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
// Some Pelco-D PTZs report positive tilt counts as "down"; this unit reports
// positive tilt counts as the positive elevation angle.
static constexpr bool kPelcoTiltPositionPositiveIsDown = false;

// Open-loop estimated rates (deg/s) — calibrate against your hardware
static constexpr float kAzRateDegPerSec = 12.0f;
static constexpr float kElRateDegPerSec = 8.0f;

// Control loop
static constexpr uint32_t kControlPeriodMs = 100;
static constexpr float kAngleEpsilonDeg = 0.5f;

// Pelco pan/tilt speed 0–63
static constexpr uint8_t kMaxPanTiltSpeed = 40;

// Hamlib NET rotctl: \dump_state second line (model id) and limits (see netrotctl.c)
static constexpr int kHamlibDumpStateModel = 2;
static constexpr double kDumpStateMinAz = 0.0;
static constexpr double kDumpStateMaxAz = 360.0;
static constexpr double kDumpStateMinEl = 0.0;
static constexpr double kDumpStateMaxEl = 90.0;

static constexpr float kParkAzimuth = 0.0f;
static constexpr float kParkElevation = 0.0f;

static constexpr const char kRotctlGetInfoModel[] = "PTS-3050DZ ESP32";
