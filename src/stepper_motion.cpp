#include "stepper_motion.h"

#include <Arduino.h>
#include <cmath>
#include <FastAccelStepper.h>
#include <HardwareSerial.h>
#include <TMCStepper.h>

#include "az_motion.h"
#include "config.h"
#include "log_buffer.h"

namespace steppers {
namespace {

FastAccelStepperEngine g_engine = FastAccelStepperEngine();
FastAccelStepper* g_az = nullptr;
FastAccelStepper* g_el = nullptr;

// UART controllers 1 and 2, remapped in begin() to the v1.00 PCB pins
// (AZ TX/RX = GPIO 2/44, EL TX/RX = GPIO 36/35). Not Arduino's default pins.
HardwareSerial TmcSerialAz(1);
HardwareSerial TmcSerialEl(2);
TMC2209Stepper g_tmc_az(&TmcSerialAz, kTmcRsenseOhm, kTmcUartAddress);
TMC2209Stepper g_tmc_el(&TmcSerialEl, kTmcRsenseOhm, kTmcUartAddress);

MotionConfig g_cfg;
bool g_en_desired = false;       // auto/idle/estop/motion requests
bool g_en_hold_off = false;      // RFI test: keep ENN off regardless of desired
bool g_drivers_enabled = false;  // actual EN pin state (coils on)
bool g_az_stalled = false;
bool g_el_stalled = false;
bool g_stall_latched = false;
uint32_t g_az_run_since_ms = 0;
uint32_t g_el_run_since_ms = 0;
uint8_t g_az_stall_hits = 0;
uint8_t g_el_stall_hits = 0;
DriverCommunication g_az_comm;
DriverCommunication g_el_comm;

static int32_t degToAzSteps(float mechDeg) {
  return static_cast<int32_t>(llroundf(mechDeg * g_cfg.az_steps_per_deg));
}

static int32_t degToElSteps(float mechDeg) {
  return static_cast<int32_t>(llroundf(mechDeg * g_cfg.el_steps_per_deg));
}

static float azStepsToMech(int32_t steps) {
  if (g_cfg.az_steps_per_deg <= 0.01f) return 0.0f;
  return static_cast<float>(steps) / g_cfg.az_steps_per_deg;
}

static float elStepsToMech(int32_t steps) {
  if (g_cfg.el_steps_per_deg <= 0.01f) return 0.0f;
  return static_cast<float>(steps) / g_cfg.el_steps_per_deg;
}

static uint32_t degPerSecToHz(float deg_s, float steps_per_deg) {
  float hz = deg_s * steps_per_deg;
  if (hz < 1.0f) hz = 1.0f;
  if (hz > 20000.0f) hz = 20000.0f;
  return static_cast<uint32_t>(hz);
}

static int32_t degPerSec2ToAccel(float deg_s2, float steps_per_deg) {
  float a = deg_s2 * steps_per_deg;
  if (a < 1.0f) a = 1.0f;
  if (a > 200000.0f) a = 200000.0f;
  return static_cast<int32_t>(a);
}

static void writeEnablePin(int pin, bool enabled) {
  const bool level = kStepperEnActiveLow ? !enabled : enabled;
  digitalWrite(pin, level ? HIGH : LOW);
}

static void applyEnablePin() {
  const bool enabled = g_en_hold_off ? false : g_en_desired;
  writeEnablePin(kAzEnPin, enabled);
  writeEnablePin(kElEnPin, enabled);
  g_drivers_enabled = enabled;
}

static uint8_t clampToff(uint8_t t) {
  if (t < kTmcToffMin) return kTmcToffMin;
  if (t > kTmcToffMax) return kTmcToffMax;
  return t;
}

static uint8_t clampTbl(uint8_t t) {
  if (t == 16 || t == 24 || t == 36 || t == 54) return t;
  return kTmcTblDefault;
}

static uint8_t clampHstrt(uint8_t t) {
  return t > kTmcHstrtMax ? kTmcHstrtMax : t;
}

static uint8_t clampHend(uint8_t t) {
  return t > kTmcHendMax ? kTmcHendMax : t;
}

static bool tmcPresent(TMC2209Stepper& drv) { return drv.version() == 0x21; }

static void applyTmcDriver(TMC2209Stepper& drv, const char* name, int sg_th, uint16_t irun,
                          uint16_t ihold, bool spread, uint8_t toff, uint8_t tbl, uint8_t hstrt,
                          uint8_t hend) {
  if (!tmcPresent(drv)) {
    logbuf::printf("tmc %s: no UART reply — skipping driver config (chip unpopulated?)\n", name);
    return;
  }
  drv.begin();
  drv.toff(clampToff(toff));
  drv.blank_time(clampTbl(tbl));
  drv.hstrt(clampHstrt(hstrt));
  drv.hend(clampHend(hend));
  drv.rms_current(irun, static_cast<float>(ihold) / static_cast<float>(irun > 0 ? irun : 1));
  drv.microsteps(kTmcMicrosteps);
  drv.en_spreadCycle(spread);
  drv.pwm_autoscale(true);
  if (sg_th > 0) {
    drv.TCOOLTHRS(0xFFFFF);
    drv.SGTHRS(static_cast<uint8_t>(sg_th > 255 ? 255 : sg_th));
  } else {
    drv.TCOOLTHRS(0);
    drv.SGTHRS(0);
  }
}

static void applySpeedAccel() {
  if (g_az) {
    g_az->setSpeedInHz(degPerSecToHz(g_cfg.vmax_az_deg_s, g_cfg.az_steps_per_deg));
    g_az->setAcceleration(degPerSec2ToAccel(g_cfg.accel_az_deg_s2, g_cfg.az_steps_per_deg));
  }
  if (g_el) {
    g_el->setSpeedInHz(degPerSecToHz(g_cfg.vmax_el_deg_s, g_cfg.el_steps_per_deg));
    g_el->setAcceleration(degPerSec2ToAccel(g_cfg.accel_el_deg_s2, g_cfg.el_steps_per_deg));
  }
}

static DriverCommunication testOneDriver(TMC2209Stepper& drv, const char* name, uint8_t addr,
                                         uint8_t toff) {
  DriverCommunication result;
  // Prefer IOIN.version — TMCStepper::test_connection() maps UART silence to
  // "no_power", which is misleading when STEP/DIR still works.
  result.version = drv.version();
  result.ifcnt = drv.IFCNT();

  if (result.version == 0x21) {
    // Confirm the interface counter moves after a register write.
    const uint8_t before = result.ifcnt;
    drv.toff(clampToff(toff));
    delay(2);
    result.ifcnt = drv.IFCNT();
    result.version = drv.version();
    if (result.version == 0x21 && result.ifcnt != before) {
      result.test_code = 0;
      result.ok = true;
    } else if (result.version == 0x21) {
      // Some clones answer IOIN but IFCNT is sticky; still treat as linked.
      result.test_code = 0;
      result.ok = true;
      logbuf::printf("tmc %s: version ok but IFCNT did not change (addr=%u)\n", name,
                     static_cast<unsigned>(addr));
    } else {
      result.test_code = 1;
      result.ok = false;
    }
  } else if (result.version == 0x00 && result.ifcnt == 0) {
    result.test_code = 2;  // no UART reply (wiring, baud, or VM for UART)
    result.ok = false;
  } else {
    result.test_code = 1;  // unexpected reply
    result.ok = false;
  }
  return result;
}

}  // namespace

bool begin() {
  pinMode(kAzEnPin, OUTPUT);
  pinMode(kElEnPin, OUTPUT);
  g_en_hold_off = false;
  g_en_desired = false;
  applyEnablePin();

  pinMode(kAzDiagPin, INPUT);
  pinMode(kElDiagPin, INPUT);

  TmcSerialAz.begin(kTmcUartBaud, SERIAL_8N1, kAzUartRxPin, kAzUartTxPin);
  TmcSerialEl.begin(kTmcUartBaud, SERIAL_8N1, kElUartRxPin, kElUartTxPin);
  TmcSerialAz.setTimeout(20);
  TmcSerialEl.setTimeout(20);
  delay(50);

  g_cfg.az_steps_per_deg = kAzStepsPerDegDefault;
  g_cfg.el_steps_per_deg = kElStepsPerDegDefault;
  g_cfg.az_north_offset_deg = kAzNorthOffsetDegDefault;
  g_cfg.vmax_az_deg_s = kMaxSpeedAzDegPerSecDefault;
  g_cfg.vmax_el_deg_s = kMaxSpeedElDegPerSecDefault;
  g_cfg.accel_az_deg_s2 = kAccelAzDegPerSec2Default;
  g_cfg.accel_el_deg_s2 = kAccelElDegPerSec2Default;
  g_cfg.az_dir_invert = kAzDirInvertDefault;
  g_cfg.el_dir_invert = kElDirInvertDefault;
  g_cfg.sg_th_az = kStallGuardThAzDefault;
  g_cfg.sg_th_el = kStallGuardThElDefault;
  g_cfg.irun_ma_az = kTmcRunCurrentMaDefault;
  g_cfg.irun_ma_el = kTmcRunCurrentMaDefault;
  g_cfg.ihold_ma_az = kTmcHoldCurrentMaDefault;
  g_cfg.ihold_ma_el = kTmcHoldCurrentMaDefault;
  g_cfg.use_spreadcycle_az = kTmcUseSpreadCycleDefault;
  g_cfg.use_spreadcycle_el = kTmcUseSpreadCycleDefault;
  g_cfg.toff_az = kTmcToffDefault;
  g_cfg.toff_el = kTmcToffDefault;
  g_cfg.tbl_az = kTmcTblDefault;
  g_cfg.tbl_el = kTmcTblDefault;
  g_cfg.hstrt_az = kTmcHstrtDefault;
  g_cfg.hstrt_el = kTmcHstrtDefault;
  g_cfg.hend_az = kTmcHendDefault;
  g_cfg.hend_el = kTmcHendDefault;

  // Enable drivers before UART test — some modules won't answer with ENN high.
  g_en_desired = true;
  applyEnablePin();
  delay(20);

  applyTmcDriver(g_tmc_az, "az", g_cfg.sg_th_az, g_cfg.irun_ma_az, g_cfg.ihold_ma_az,
                 g_cfg.use_spreadcycle_az, g_cfg.toff_az, g_cfg.tbl_az, g_cfg.hstrt_az, g_cfg.hend_az);
  applyTmcDriver(g_tmc_el, "el", g_cfg.sg_th_el, g_cfg.irun_ma_el, g_cfg.ihold_ma_el,
                 g_cfg.use_spreadcycle_el, g_cfg.toff_el, g_cfg.tbl_el, g_cfg.hstrt_el, g_cfg.hend_el);
  testDriverCommunication();

  g_engine.init();
  g_az = g_engine.stepperConnectToPin(kAzStepPin);
  g_el = g_engine.stepperConnectToPin(kElStepPin);
  if (!g_az || !g_el) {
    logbuf::println("steppers: FastAccelStepper connect failed");
    return false;
  }

  g_az->setDirectionPin(kAzDirPin, g_cfg.az_dir_invert);
  g_el->setDirectionPin(kElDirPin, g_cfg.el_dir_invert);
  g_az->setAutoEnable(false);
  g_el->setAutoEnable(false);
  applySpeedAccel();

  logbuf::printf("steppers: ready µstep=%u az_spd=%.2f el_spd=%.2f az=%s el=%s\n",
                 static_cast<unsigned>(kTmcMicrosteps), static_cast<double>(g_cfg.az_steps_per_deg),
                 static_cast<double>(g_cfg.el_steps_per_deg),
                 g_cfg.use_spreadcycle_az ? "spreadCycle" : "stealthChop",
                 g_cfg.use_spreadcycle_el ? "spreadCycle" : "stealthChop");
  logbuf::printf("steppers: az en=%d uart tx=%d rx=%d  el en=%d uart tx=%d rx=%d\n", kAzEnPin,
                 kAzUartTxPin, kAzUartRxPin, kElEnPin, kElUartTxPin, kElUartRxPin);
  return true;
}

void applyConfig(const MotionConfig& cfg) {
  g_cfg = cfg;
  if (g_cfg.az_steps_per_deg < 0.1f) g_cfg.az_steps_per_deg = 0.1f;
  if (g_cfg.el_steps_per_deg < 0.1f) g_cfg.el_steps_per_deg = 0.1f;
  if (g_az) g_az->setDirectionPin(kAzDirPin, g_cfg.az_dir_invert);
  if (g_el) g_el->setDirectionPin(kElDirPin, g_cfg.el_dir_invert);
  applyTmcDriver(g_tmc_az, "az", g_cfg.sg_th_az, g_cfg.irun_ma_az, g_cfg.ihold_ma_az,
                 g_cfg.use_spreadcycle_az, g_cfg.toff_az, g_cfg.tbl_az, g_cfg.hstrt_az, g_cfg.hend_az);
  applyTmcDriver(g_tmc_el, "el", g_cfg.sg_th_el, g_cfg.irun_ma_el, g_cfg.ihold_ma_el,
                 g_cfg.use_spreadcycle_el, g_cfg.toff_el, g_cfg.tbl_el, g_cfg.hstrt_el, g_cfg.hend_el);
  applySpeedAccel();
  logbuf::printf("steppers: az %s toff=%u tbl=%u hstrt=%u hend=%u irun=%umA ihold=%umA\n",
                 g_cfg.use_spreadcycle_az ? "spreadCycle" : "stealthChop",
                 static_cast<unsigned>(g_cfg.toff_az), static_cast<unsigned>(g_cfg.tbl_az),
                 static_cast<unsigned>(g_cfg.hstrt_az), static_cast<unsigned>(g_cfg.hend_az),
                 static_cast<unsigned>(g_cfg.irun_ma_az), static_cast<unsigned>(g_cfg.ihold_ma_az));
  logbuf::printf("steppers: el %s toff=%u tbl=%u hstrt=%u hend=%u irun=%umA ihold=%umA\n",
                 g_cfg.use_spreadcycle_el ? "spreadCycle" : "stealthChop",
                 static_cast<unsigned>(g_cfg.toff_el), static_cast<unsigned>(g_cfg.tbl_el),
                 static_cast<unsigned>(g_cfg.hstrt_el), static_cast<unsigned>(g_cfg.hend_el),
                 static_cast<unsigned>(g_cfg.irun_ma_el), static_cast<unsigned>(g_cfg.ihold_ma_el));
}

const MotionConfig& config() { return g_cfg; }

const char* communicationText(uint8_t testCode) {
  switch (testCode) {
    case 0:
      return "ok";
    case 1:
      return "bad_reply";
    case 2:
      return "no_reply";
    default:
      return "not_tested";
  }
}

void testDriverCommunication() {
  // Register-only; does not step. STEP/DIR motion can work even when this fails.
  g_az_comm = testOneDriver(g_tmc_az, "az", kTmcUartAddress, g_cfg.toff_az);
  g_el_comm = testOneDriver(g_tmc_el, "el", kTmcUartAddress, g_cfg.toff_el);
  logbuf::printf("tmc uart: az=%s version=0x%02X ifcnt=%u addr=%u\n",
                 communicationText(g_az_comm.test_code), static_cast<unsigned>(g_az_comm.version),
                 static_cast<unsigned>(g_az_comm.ifcnt), static_cast<unsigned>(kTmcUartAddress));
  logbuf::printf("tmc uart: el=%s version=0x%02X ifcnt=%u addr=%u\n",
                 communicationText(g_el_comm.test_code), static_cast<unsigned>(g_el_comm.version),
                 static_cast<unsigned>(g_el_comm.ifcnt), static_cast<unsigned>(kTmcUartAddress));
  if (!g_az_comm.ok || !g_el_comm.ok) {
    logbuf::println(
        "tmc uart FAILED (STEP/DIR can still move). Check: ESP TX-[1k]-PDN, ESP RX--PDN, "
        "common GND, VM on, dedicated UART per driver (default addr 0)");
  }
}

DriverCommunication azCommunication() { return g_az_comm; }
DriverCommunication elCommunication() { return g_el_comm; }

void setDriversEnabled(bool enabled) {
  if (!enabled) forceStop();
  const bool was = g_drivers_enabled;
  g_en_desired = enabled;
  applyEnablePin();
  if (g_drivers_enabled && !was) delay(2);
}

bool driversEnabled() { return g_drivers_enabled; }

void setDriversEnHoldOff(bool hold_off) {
  g_en_hold_off = hold_off;
  applyEnablePin();
  logbuf::printf("driver EN %s (coils %s; step/dir still run)\n", hold_off ? "HOLD OFF" : "auto",
                 g_drivers_enabled ? "on" : "off");
}

bool driversEnHoldOff() { return g_en_hold_off; }

void setAzSteps(int32_t steps) {
  if (g_az) g_az->setCurrentPosition(steps);
}

void setElSteps(int32_t steps) {
  if (g_el) g_el->setCurrentPosition(steps);
}

int32_t azSteps() { return g_az ? g_az->getCurrentPosition() : 0; }
int32_t elSteps() { return g_el ? g_el->getCurrentPosition() : 0; }

float azMechDeg() { return azStepsToMech(azSteps()); }
float elMechDeg() { return elStepsToMech(elSteps()); }

float userAzDeg() { return azMechDeg() - g_cfg.az_north_offset_deg; }
float userElDeg() { return elMechDeg(); }

void setUserAzDeg(float azDeg) {
  const float mechAz = azDeg + g_cfg.az_north_offset_deg;
  setAzSteps(degToAzSteps(mechAz));
}

void stop() {
  // Uses setAcceleration for deceleration (same value as accel).
  if (g_az) g_az->stopMove();
  if (g_el) g_el->stopMove();
}

void forceStop() {
  if (g_az) g_az->forceStopAndNewPosition(g_az->getCurrentPosition());
  if (g_el) g_el->forceStopAndNewPosition(g_el->getCurrentPosition());
}

bool isRunning() { return azRunning() || elRunning(); }
bool azRunning() { return g_az && g_az->isRunning(); }
bool elRunning() { return g_el && g_el->isRunning(); }

void moveToUser(float azDeg, float elDeg, float el_deg_per_sec_cap) {
  // Step/dir still run when EN is held off (RFI isolate). E-stop stops motion elsewhere.
  if (!g_az || !g_el) return;
  applySpeedAccel();
  if (el_deg_per_sec_cap > 0.05f) {
    g_el->setSpeedInHz(degPerSecToHz(el_deg_per_sec_cap, g_cfg.el_steps_per_deg));
  }
  float az = azClampUser(azDeg, kAzUserMinDeg, kAzUserMaxDeg);
  const float cur = userAzDeg();
  // Already outside the window: only crawl back to the nearest edge (never a 360° leap).
  if (cur < kAzUserMinDeg) az = kAzUserMinDeg;
  if (cur > kAzUserMaxDeg) az = kAzUserMaxDeg;
  const float el = elClampUser(elDeg, kElUserMinDeg, kElUserMaxDeg);
  const float mechAz = az + g_cfg.az_north_offset_deg;
  g_az->moveTo(degToAzSteps(mechAz));
  g_el->moveTo(degToElSteps(el));
}

void startJog(int dirBits, float speedScale01to1) {
  if (speedScale01to1 < 0.05f) speedScale01to1 = 0.05f;
  if (speedScale01to1 > 1.0f) speedScale01to1 = 1.0f;
  startJogAtDegPerSec(dirBits, g_cfg.vmax_az_deg_s * speedScale01to1, g_cfg.vmax_el_deg_s * speedScale01to1);
}

void startJogAtDegPerSec(int dirBits, float azDegPerSec, float elDegPerSec) {
  if (!g_az || !g_el) {
    static uint32_t s_last_log_ms = 0;
    const uint32_t now = millis();
    if (now - s_last_log_ms > 1000) {
      s_last_log_ms = now;
      logbuf::printf("jog refused: az=%d el=%d\n", g_az ? 1 : 0, g_el ? 1 : 0);
    }
    return;
  }
  if (azDegPerSec < 0.05f) azDegPerSec = 0.05f;
  if (elDegPerSec < 0.05f) elDegPerSec = 0.05f;

  bool left = (dirBits & (1 << 3)) || (dirBits & (1 << 5)) || (dirBits & (1 << 7));
  bool right = (dirBits & (1 << 4)) || (dirBits & (1 << 6)) || (dirBits & (1 << 8));
  const bool up = (dirBits & (1 << 1)) || (dirBits & (1 << 5)) || (dirBits & (1 << 6));
  const bool down = (dirBits & (1 << 2)) || (dirBits & (1 << 7)) || (dirBits & (1 << 8));
  const bool want_az = left || right;

  g_az->setSpeedInHz(degPerSecToHz(azDegPerSec, g_cfg.az_steps_per_deg));
  g_el->setSpeedInHz(degPerSecToHz(elDegPerSec, g_cfg.el_steps_per_deg));
  g_az->setAcceleration(degPerSec2ToAccel(g_cfg.accel_az_deg_s2, g_cfg.az_steps_per_deg));
  g_el->setAcceleration(degPerSec2ToAccel(g_cfg.accel_el_deg_s2, g_cfg.el_steps_per_deg));

  if (left && azAtMin()) left = false;
  if (right && azAtMax()) right = false;

  if (left && !right) {
    g_az->runBackward();
  } else if (right && !left) {
    g_az->runForward();
  } else {
    if (want_az) {
      static uint32_t s_last_lim_ms = 0;
      const uint32_t now = millis();
      if (now - s_last_lim_ms > 1000) {
        s_last_lim_ms = now;
        logbuf::printf("az jog blocked at soft ±270 (az=%.2f)\n", static_cast<double>(userAzDeg()));
      }
    }
    g_az->stopMove();
  }

  if (up && !down) {
    g_el->runForward();
  } else if (down && !up) {
    g_el->runBackward();
  } else {
    g_el->stopMove();
  }
}

void stopJog() { stop(); }

void testJogRelative(bool axisAz, int dirSign, float deg, bool ignoreAzTravelLimit) {
  if (!g_az || !g_el) return;
  if (deg < 0.1f) deg = 0.1f;
  applySpeedAccel();
  float signedDeg = (dirSign >= 0) ? deg : -deg;
  if (axisAz) {
    if (!ignoreAzTravelLimit) {
      signedDeg = azClipRelative(userAzDeg(), signedDeg, kAzUserMinDeg, kAzUserMaxDeg);
      if (fabsf(signedDeg) < 0.05f) return;
    }
    g_az->move(degToAzSteps(signedDeg));
  } else {
    g_el->move(degToElSteps(signedDeg));
  }
}

bool pollStall() {
  const uint32_t now = millis();

  if (!azRunning()) {
    g_az_run_since_ms = 0;
    g_az_stall_hits = 0;
  } else if (g_az_run_since_ms == 0) {
    g_az_run_since_ms = now;
  }

  if (!elRunning()) {
    g_el_run_since_ms = 0;
    g_el_stall_hits = 0;
  } else if (g_el_run_since_ms == 0) {
    g_el_run_since_ms = now;
  }

  if (!isRunning()) return g_stall_latched;

  auto axisStalling = [&](TMC2209Stepper& tmc, int sg_th, int diagPin, uint8_t& hits) -> bool {
    if (sg_th <= 0) {
      hits = 0;
      return false;
    }
    // TMC2209: stall when SG_RESULT < SGTHRS*2 (datasheet).
    const uint16_t sg = tmc.SG_RESULT();
    const uint16_t thresh = static_cast<uint16_t>(sg_th) * 2u;
    bool stall = (sg < thresh);
    if (kStallUseDiagPins) {
      stall = stall || (digitalRead(diagPin) == HIGH);
    }
    if (stall) {
      if (hits < 255) hits++;
    } else {
      hits = 0;
    }
    return hits >= kStallConfirmSamples;
  };

  if (g_cfg.sg_th_az > 0 && azRunning() && (now - g_az_run_since_ms) >= kStallArmDelayMs) {
    if (axisStalling(g_tmc_az, g_cfg.sg_th_az, kAzDiagPin, g_az_stall_hits)) {
      g_az_stalled = true;
      g_stall_latched = true;
      if (g_az) g_az->forceStopAndNewPosition(g_az->getCurrentPosition());
      logbuf::printf("stall: az sg=%u th=%d (need sg<%u)\n", static_cast<unsigned>(g_tmc_az.SG_RESULT()),
                     g_cfg.sg_th_az, static_cast<unsigned>(g_cfg.sg_th_az * 2));
      g_az_stall_hits = 0;
    }
  }

  if (g_cfg.sg_th_el > 0 && elRunning() && (now - g_el_run_since_ms) >= kStallArmDelayMs) {
    if (axisStalling(g_tmc_el, g_cfg.sg_th_el, kElDiagPin, g_el_stall_hits)) {
      g_el_stalled = true;
      g_stall_latched = true;
      if (g_el) g_el->forceStopAndNewPosition(g_el->getCurrentPosition());
      logbuf::printf("stall: el sg=%u th=%d (need sg<%u)\n", static_cast<unsigned>(g_tmc_el.SG_RESULT()),
                     g_cfg.sg_th_el, static_cast<unsigned>(g_cfg.sg_th_el * 2));
      g_el_stall_hits = 0;
    }
  }

  return g_stall_latched;
}

void clearStall() {
  g_az_stalled = false;
  g_el_stalled = false;
  g_stall_latched = false;
  g_az_stall_hits = 0;
  g_el_stall_hits = 0;
}

bool stalled() { return g_stall_latched; }
bool azStalled() { return g_az_stalled; }
bool elStalled() { return g_el_stalled; }

void forceStopOnElMax() {
  if (g_el && g_el->isRunning()) {
    g_el->forceStopAndNewPosition(g_el->getCurrentPosition());
  }
}

void forceStopOnElMin() {
  if (g_el && g_el->isRunning()) {
    g_el->forceStopAndNewPosition(g_el->getCurrentPosition());
  }
}

void forceStopAz() {
  if (g_az && g_az->isRunning()) {
    g_az->forceStopAndNewPosition(g_az->getCurrentPosition());
  }
}

bool azAtMin() { return azAtOrPastMin(userAzDeg(), kAzUserMinDeg); }
bool azAtMax() { return azAtOrPastMax(userAzDeg(), kAzUserMaxDeg); }

bool azMovingLeft() {
  if (!g_az || !g_az->isRunning()) return false;
  return g_az->getCurrentSpeedInMilliHz() < 0;
}

bool azMovingRight() {
  if (!g_az || !g_az->isRunning()) return false;
  return g_az->getCurrentSpeedInMilliHz() > 0;
}

}  // namespace steppers
