#include "stepper_motion.h"

#include <Arduino.h>
#include <FastAccelStepper.h>
#include <HardwareSerial.h>
#include <TMCStepper.h>

#include "config.h"
#include "log_buffer.h"

namespace steppers {
namespace {

FastAccelStepperEngine g_engine = FastAccelStepperEngine();
FastAccelStepper* g_az = nullptr;
FastAccelStepper* g_el = nullptr;

HardwareSerial TmcSerial(1);
TMC2209Stepper g_tmc_az(&TmcSerial, kTmcRsenseOhm, kTmcAzAddress);
TMC2209Stepper g_tmc_el(&TmcSerial, kTmcRsenseOhm, kTmcElAddress);

MotionConfig g_cfg;
bool g_drivers_enabled = false;
bool g_az_stalled = false;
bool g_el_stalled = false;
bool g_stall_latched = false;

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

static void writeEnablePin(bool enabled) {
  const bool level = kStepperEnActiveLow ? !enabled : enabled;
  digitalWrite(kStepperEnPin, level ? HIGH : LOW);
  g_drivers_enabled = enabled;
}

static void applyTmcDriver(TMC2209Stepper& drv, int sg_th, uint16_t irun, uint16_t ihold) {
  drv.begin();
  drv.toff(4);
  drv.blank_time(24);
  drv.rms_current(irun, static_cast<float>(ihold) / static_cast<float>(irun > 0 ? irun : 1));
  drv.microsteps(kTmcMicrosteps);
  drv.en_spreadCycle(false);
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

}  // namespace

bool begin() {
  pinMode(kStepperEnPin, OUTPUT);
  writeEnablePin(false);

  pinMode(kAzDiagPin, INPUT);
  pinMode(kElDiagPin, INPUT);

  TmcSerial.begin(kTmcUartBaud, SERIAL_8N1, kTmcUartRxPin, kTmcUartTxPin);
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
  g_cfg.irun_ma = kTmcRunCurrentMaDefault;
  g_cfg.ihold_ma = kTmcHoldCurrentMaDefault;

  applyTmcDriver(g_tmc_az, g_cfg.sg_th_az, g_cfg.irun_ma, g_cfg.ihold_ma);
  applyTmcDriver(g_tmc_el, g_cfg.sg_th_el, g_cfg.irun_ma, g_cfg.ihold_ma);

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

  writeEnablePin(true);
  logbuf::printf("steppers: ready µstep=%u az_spd=%.2f el_spd=%.2f\n",
                 static_cast<unsigned>(kTmcMicrosteps), static_cast<double>(g_cfg.az_steps_per_deg),
                 static_cast<double>(g_cfg.el_steps_per_deg));
  return true;
}

void applyConfig(const MotionConfig& cfg) {
  g_cfg = cfg;
  if (g_cfg.az_steps_per_deg < 0.1f) g_cfg.az_steps_per_deg = 0.1f;
  if (g_cfg.el_steps_per_deg < 0.1f) g_cfg.el_steps_per_deg = 0.1f;
  if (g_az) g_az->setDirectionPin(kAzDirPin, g_cfg.az_dir_invert);
  if (g_el) g_el->setDirectionPin(kElDirPin, g_cfg.el_dir_invert);
  applyTmcDriver(g_tmc_az, g_cfg.sg_th_az, g_cfg.irun_ma, g_cfg.ihold_ma);
  applyTmcDriver(g_tmc_el, g_cfg.sg_th_el, g_cfg.irun_ma, g_cfg.ihold_ma);
  applySpeedAccel();
}

const MotionConfig& config() { return g_cfg; }

void setDriversEnabled(bool enabled) {
  if (!enabled) stop();
  writeEnablePin(enabled);
}

bool driversEnabled() { return g_drivers_enabled; }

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

void stop() {
  if (g_az) g_az->forceStopAndNewPosition(g_az->getCurrentPosition());
  if (g_el) g_el->forceStopAndNewPosition(g_el->getCurrentPosition());
}

bool isRunning() { return azRunning() || elRunning(); }
bool azRunning() { return g_az && g_az->isRunning(); }
bool elRunning() { return g_el && g_el->isRunning(); }

void moveToUser(float azDeg, float elDeg) {
  if (!g_drivers_enabled || !g_az || !g_el) return;
  applySpeedAccel();
  const float mechAz = azDeg + g_cfg.az_north_offset_deg;
  g_az->moveTo(degToAzSteps(mechAz));
  g_el->moveTo(degToElSteps(elDeg));
}

void startJog(int dirBits, float speedScale01to1) {
  if (!g_drivers_enabled || !g_az || !g_el) return;
  if (speedScale01to1 < 0.05f) speedScale01to1 = 0.05f;
  if (speedScale01to1 > 1.0f) speedScale01to1 = 1.0f;

  const bool left = (dirBits & (1 << 3)) || (dirBits & (1 << 5)) || (dirBits & (1 << 7));
  const bool right = (dirBits & (1 << 4)) || (dirBits & (1 << 6)) || (dirBits & (1 << 8));
  const bool up = (dirBits & (1 << 1)) || (dirBits & (1 << 5)) || (dirBits & (1 << 6));
  const bool down = (dirBits & (1 << 2)) || (dirBits & (1 << 7)) || (dirBits & (1 << 8));

  g_az->setSpeedInHz(degPerSecToHz(g_cfg.vmax_az_deg_s * speedScale01to1, g_cfg.az_steps_per_deg));
  g_el->setSpeedInHz(degPerSecToHz(g_cfg.vmax_el_deg_s * speedScale01to1, g_cfg.el_steps_per_deg));
  g_az->setAcceleration(degPerSec2ToAccel(g_cfg.accel_az_deg_s2, g_cfg.az_steps_per_deg));
  g_el->setAcceleration(degPerSec2ToAccel(g_cfg.accel_el_deg_s2, g_cfg.el_steps_per_deg));

  if (left && !right) {
    g_az->runBackward();
  } else if (right && !left) {
    g_az->runForward();
  } else {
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

void testJogRelative(bool axisAz, int dirSign, float deg) {
  if (!g_drivers_enabled || !g_az || !g_el) return;
  if (deg < 0.1f) deg = 0.1f;
  applySpeedAccel();
  const float signedDeg = (dirSign >= 0) ? deg : -deg;
  if (axisAz) {
    g_az->move(degToAzSteps(signedDeg));
  } else {
    g_el->move(degToElSteps(signedDeg));
  }
}

bool pollStall() {
  if (!isRunning()) return g_stall_latched;

  if (g_cfg.sg_th_az > 0 && azRunning()) {
    const bool diag = digitalRead(kAzDiagPin) == HIGH;
    const uint16_t sg = g_tmc_az.SG_RESULT();
    // DIAG asserts on stall when SGTHRS configured; also treat very low SG while moving.
    if (diag || sg < 20) {
      g_az_stalled = true;
      g_stall_latched = true;
      if (g_az) g_az->forceStopAndNewPosition(g_az->getCurrentPosition());
      logbuf::printf("stall: az diag=%d sg=%u\n", diag ? 1 : 0, static_cast<unsigned>(sg));
    }
  }
  if (g_cfg.sg_th_el > 0 && elRunning()) {
    const bool diag = digitalRead(kElDiagPin) == HIGH;
    const uint16_t sg = g_tmc_el.SG_RESULT();
    if (diag || sg < 20) {
      g_el_stalled = true;
      g_stall_latched = true;
      if (g_el) g_el->forceStopAndNewPosition(g_el->getCurrentPosition());
      logbuf::printf("stall: el diag=%d sg=%u\n", diag ? 1 : 0, static_cast<unsigned>(sg));
    }
  }
  return g_stall_latched;
}

void clearStall() {
  g_az_stalled = false;
  g_el_stalled = false;
  g_stall_latched = false;
}

bool stalled() { return g_stall_latched; }
bool azStalled() { return g_az_stalled; }
bool elStalled() { return g_el_stalled; }

void forceStopOnElMax() {
  if (g_el && g_el->isRunning()) {
    g_el->forceStopAndNewPosition(g_el->getCurrentPosition());
  }
}

}  // namespace steppers
