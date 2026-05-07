/**
 * ESP32: Hamlib rotctld-compatible TCP -> RS485 Pelco-D pan/tilt.
 * Compatible with `rotctl -m 2 -r host[:4533]` (NET rotctl) and rotctld clients.
 *
 * Default protocol (see Hamlib rotctl_parse / rotctld.1): get commands return
 * values without RPRT on success; other commands end with "RPRT x\n".
 */
// NOTE: This file is the single source of truth (PlatformIO-only project).

#include <Arduino.h>
#include <WiFi.h>
#include <cmath>
#include <cstring>

#include "config.h"
#include "log_buffer.h"
#include "rotator_app.h"
#include "web_ui.h"

// Hamlib RIG_E* (wire format is negative of these small integers)
static constexpr int kRigOk = 0;
static constexpr int kRigEinval = -1;   // RIG_EINVAL
static constexpr int kRigEnimpl = -4;   // RIG_ENIMPL
static constexpr int kRigEnavail = -11; // RIG_ENAVAIL

// Hamlib ROT_MOVE_* (rotator.h)
static constexpr int kMoveUp = 1 << 1;
static constexpr int kMoveDown = 1 << 2;
static constexpr int kMoveLeft = 1 << 3;
static constexpr int kMoveRight = 1 << 4;
static constexpr int kMoveUpLeft = 1 << 5;
static constexpr int kMoveUpRight = 1 << 6;
static constexpr int kMoveDownLeft = 1 << 7;
static constexpr int kMoveDownRight = 1 << 8;

static constexpr uint8_t kPelcoPanLeft = 0x04;
static constexpr uint8_t kPelcoPanRight = 0x02;
static constexpr uint8_t kPelcoTiltUp = 0x08;
static constexpr uint8_t kPelcoTiltDown = 0x10;

static HardwareSerial Rs485(kRsSerialPortNum);
static SemaphoreHandle_t g_rs485_mutex = nullptr;

static float g_az = 0.0f;
static float g_el = 0.0f;
static float g_target_az = 0.0f;
static float g_target_el = 0.0f;
static bool g_has_target = false;
static bool g_stopped = true;
static volatile bool g_estop = false;

// Jog: Hamlib M command (0 = not jogging). Speed -1 means "no change" (Hamlib).
static int g_move_dir = 0;
static int g_move_speed = 50;
static int g_last_move_speed = 50;

static float normalizeAzError(float target, float current) {
  float e = target - current;
  while (e > 180.0f) e -= 360.0f;
  while (e < -180.0f) e += 360.0f;
  return e;
}

static void rs485WriteNoLock(const uint8_t* data, size_t len) {
  if (!kRs485AutoDirection) {
    digitalWrite(kRs485DeRePin, HIGH);
    delayMicroseconds(50);
  }
  Rs485.write(data, len);
  Rs485.flush();
  if (!kRs485AutoDirection) {
    delayMicroseconds(50);
    digitalWrite(kRs485DeRePin, LOW);
  }
}

static void rs485Write(const uint8_t* data, size_t len) {
  if (g_rs485_mutex) xSemaphoreTake(g_rs485_mutex, portMAX_DELAY);
  rs485WriteNoLock(data, len);
  if (g_rs485_mutex) xSemaphoreGive(g_rs485_mutex);
}

static void rs485DrainInput() {
  while (Rs485.available()) (void)Rs485.read();
}

static bool pelcoDReadReply(uint8_t expectedCmd2, uint16_t& outRaw) {
  const uint32_t deadline = millis() + kPelcoQueryTimeoutMs;
  uint8_t buf[7];
  size_t n = 0;
  while (millis() < deadline) {
    while (Rs485.available() && n < sizeof(buf)) {
      buf[n++] = static_cast<uint8_t>(Rs485.read());
    }
    if (n >= sizeof(buf)) {
      // resync: find 0xFF
      size_t start = 0;
      while (start < n && buf[start] != 0xFF) start++;
      if (start > 0 && start < n) {
        memmove(buf, buf + start, n - start);
        n -= start;
      }
      if (n < sizeof(buf)) continue;

      // basic validate
      if (buf[0] != 0xFF) {
        n = 0;
        continue;
      }
      if (buf[1] != kPelcoAddress) {
        n = 0;
        continue;
      }
      if (buf[3] != expectedCmd2) {
        n = 0;
        continue;
      }
      const uint16_t sum = buf[1] + buf[2] + buf[3] + buf[4] + buf[5];
      if (static_cast<uint8_t>(sum & 0xFF) != buf[6]) {
        n = 0;
        continue;
      }
      outRaw = (static_cast<uint16_t>(buf[4]) << 8) | static_cast<uint16_t>(buf[5]);
      return true;
    }
    delay(1);
  }
  return false;
}

static float pelcoRawAngleToSignedDeg(uint16_t raw) {
  float deg = static_cast<float>(raw) / static_cast<float>(kPelcoAngleScale);
  if (raw > 18000) deg = (static_cast<float>(raw) - 36000.0f) / static_cast<float>(kPelcoAngleScale);
  return deg;
}

static bool pelcoDQueryPosition(float& outAzDeg, float& outElDeg) {
  if (kPelcoProtocol != PelcoProtocol::D) return false;
  if (!kPelcoQueryPositionOverRs485) return false;

  if (g_rs485_mutex) xSemaphoreTake(g_rs485_mutex, portMAX_DELAY);
  rs485DrainInput();

  // Query pan position: cmd2=0x51, data2=0x01. Reply cmd2=0x59 with MSB/LSB.
  uint8_t qPan[7] = {0xFF, kPelcoAddress, 0x00, 0x51, 0x00, 0x01, 0x00};
  qPan[6] = static_cast<uint8_t>((qPan[1] + qPan[2] + qPan[3] + qPan[4] + qPan[5]) & 0xFF);
  rs485WriteNoLock(qPan, sizeof(qPan));

  uint16_t panRaw = 0;
  bool okPan = pelcoDReadReply(0x59, panRaw);

  // Query tilt position: cmd2=0x53. Reply cmd2=0x5B with MSB/LSB.
  rs485DrainInput();
  uint8_t qTilt[7] = {0xFF, kPelcoAddress, 0x00, 0x53, 0x00, 0x01, 0x00};
  qTilt[6] = static_cast<uint8_t>((qTilt[1] + qTilt[2] + qTilt[3] + qTilt[4] + qTilt[5]) & 0xFF);
  rs485WriteNoLock(qTilt, sizeof(qTilt));

  uint16_t tiltRaw = 0;
  bool okTilt = pelcoDReadReply(0x5B, tiltRaw);

  if (g_rs485_mutex) xSemaphoreGive(g_rs485_mutex);

  if (!okPan || !okTilt) return false;

  // Pan: 0..35999 at 0.01° resolution
  outAzDeg = fmodf(static_cast<float>(panRaw) / static_cast<float>(kPelcoAngleScale) + 360.0f, 360.0f);

  const float tiltDeg = pelcoRawAngleToSignedDeg(tiltRaw);
  outElDeg = kPelcoTiltPositionPositiveIsDown ? -tiltDeg : tiltDeg;

  logbuf::printf("pelco pos raw pan=%u tilt=%u signed_tilt=%.2f -> az=%.2f el=%.2f\n",
                 static_cast<unsigned>(panRaw), static_cast<unsigned>(tiltRaw),
                 static_cast<double>(tiltDeg), static_cast<double>(outAzDeg),
                 static_cast<double>(outElDeg));
  return true;
}

static void pelcoSend(uint8_t cmd1, uint8_t cmd2, uint8_t data1, uint8_t data2) {
  if (kPelcoProtocol == PelcoProtocol::P) {
    // Pelco-P (8 bytes): A0 addr data1 data2 data3 data4 AF checksum
    // checksum = XOR of bytes 1..7 (STX..ETX).
    uint8_t addr = (kPelcoAddress > 0) ? static_cast<uint8_t>(kPelcoAddress - 1) : 0;
    uint8_t buf[8];
    buf[0] = 0xA0;
    buf[1] = addr;
    buf[2] = cmd1;
    buf[3] = cmd2;
    buf[4] = data1;
    buf[5] = data2;
    buf[6] = 0xAF;
    uint8_t cks = 0;
    for (int i = 0; i < 7; i++) cks ^= buf[i];
    buf[7] = cks;
    rs485Write(buf, sizeof(buf));
  } else {
    // Pelco-D (7 bytes): FF addr cmd1 cmd2 data1 data2 checksum
    // checksum = SUM of bytes 2..6 (addr..data2), low 8 bits.
    uint8_t buf[7];
    buf[0] = 0xFF;
    buf[1] = kPelcoAddress;
    buf[2] = cmd1;
    buf[3] = cmd2;
    buf[4] = data1;
    buf[5] = data2;
    uint16_t sum = buf[1] + buf[2] + buf[3] + buf[4] + buf[5];
    buf[6] = static_cast<uint8_t>(sum & 0xFF);
    rs485Write(buf, sizeof(buf));
  }
}

static bool g_stop_sent = false;
static void pelcoStop() { pelcoSend(0x00, 0x00, 0x00, 0x00); }

static void pelcoStopOnce() {
  if (g_stop_sent) return;
  pelcoStop();
  g_stop_sent = true;
}

static uint8_t mapSpeedToPelco(int speed1to100) {
  if (speed1to100 < 1) speed1to100 = 1;
  if (speed1to100 > 100) speed1to100 = 100;
  int p = (speed1to100 * 63) / 100;
  if (p < 1) p = 1;
  if (p > 63) p = 63;
  return static_cast<uint8_t>(p);
}

static void applyJogPelco(int dir, int speed1to100) {
  const uint8_t sp = mapSpeedToPelco(speed1to100);
  uint8_t cmd2 = 0;
  uint8_t pan = 0;
  uint8_t tilt = 0;

  if (dir & kMoveLeft) {
    cmd2 |= kPelcoPanLeft;
    pan = sp;
  } else if (dir & kMoveRight) {
    cmd2 |= kPelcoPanRight;
    pan = sp;
  }

  if (dir & kMoveUp) {
    cmd2 |= kPelcoTiltUp;
    tilt = sp;
  } else if (dir & kMoveDown) {
    cmd2 |= kPelcoTiltDown;
    tilt = sp;
  }

  if (cmd2 == 0) {
    pelcoStopOnce();
    return;
  }
  g_stop_sent = false;
  pelcoSend(0x00, cmd2, pan, tilt);
}

static void controlTask(void* /*param*/) {
  logbuf::println("ControlTask Begin");
  TickType_t last = xTaskGetTickCount();
  uint32_t last_pos_query_ms = 0;
  uint32_t last_pos_change_ms = 0;
  float last_az = g_az;
  float last_el = g_el;
  uint32_t query_fail_count = 0;
  for (;;) {
    vTaskDelayUntil(&last, pdMS_TO_TICKS(kControlPeriodMs));
    const float dt = static_cast<float>(kControlPeriodMs) / 1000.0f;

    if (g_move_dir != 0) {
      applyJogPelco(g_move_dir, g_move_speed);
      const float azrate = kAzRateDegPerSec * (mapSpeedToPelco(g_move_speed) / 63.0f);
      const float elrate = kElRateDegPerSec * (mapSpeedToPelco(g_move_speed) / 63.0f);
      if (g_move_dir & kMoveLeft) {
        g_az -= azrate * dt;
        while (g_az < 0.0f) g_az += 360.0f;
      }
      if (g_move_dir & kMoveRight) {
        g_az += azrate * dt;
        while (g_az >= 360.0f) g_az -= 360.0f;
      }
      if (g_move_dir & kMoveUp) {
        g_el += elrate * dt;
        if (g_el > 90.0f) g_el = 90.0f;
      }
      if (g_move_dir & kMoveDown) {
        g_el -= elrate * dt;
        if (g_el < 0.0f) g_el = 0.0f;
      }
      continue;
    }

    if (!g_has_target || g_stopped) {
      pelcoStopOnce();
      continue;
    }

    // During target tracking, avoid querying RS485 every control tick. If the head
    // is hard-stopped (end stop / jam), continuous query timeouts can starve the
    // system and trigger watchdog resets.
    //
    // Query at a lower rate and detect "no progress" to fail-safe stop.
    const uint32_t now_ms = millis();
    if (now_ms - last_pos_query_ms >= 500) {
      last_pos_query_ms = now_ms;
      float az = g_az, el = g_el;
      if (pelcoDQueryPosition(az, el)) {
        query_fail_count = 0;
        g_az = az;
        g_el = el;
      } else {
        query_fail_count++;
      }
    }

    // Progress detection: if az/el aren't changing for too long while target
    // remains far away, stop and clear target.
    const float da = fabsf(normalizeAzError(g_az, last_az));
    const float de = fabsf(g_el - last_el);
    if (da > 0.05f || de > 0.05f) {
      last_pos_change_ms = now_ms;
      last_az = g_az;
      last_el = g_el;
    } else if (last_pos_change_ms == 0) {
      last_pos_change_ms = now_ms;
    }

    float err_az = normalizeAzError(g_target_az, g_az);
    float err_el = g_target_el - g_el;

    if ((fabsf(err_az) > 2.0f || fabsf(err_el) > 2.0f) &&
        (now_ms - last_pos_change_ms) > 4000) {
      logbuf::printf("failsafe: no progress to target (az_err=%.2f el_err=%.2f). stopping.\n",
                     static_cast<double>(err_az), static_cast<double>(err_el));
      g_has_target = false;
      g_stopped = true;
      pelcoStop();
      g_stop_sent = true;
      continue;
    }

    if (query_fail_count >= 10) {
      logbuf::printf("failsafe: position query failing. stopping.\n");
      query_fail_count = 0;
      g_has_target = false;
      g_stopped = true;
      pelcoStop();
      g_stop_sent = true;
      continue;
    }

    if (fabsf(err_az) < kAngleEpsilonDeg && fabsf(err_el) < kAngleEpsilonDeg) {
      g_az = g_target_az;
      g_el = g_target_el;
      g_has_target = false;
      pelcoStopOnce();
      continue;
    }

    const float step_az =
        (fabsf(err_az) < kAngleEpsilonDeg)
            ? 0.0f
            : copysignf(fminf(fabsf(err_az), kAzRateDegPerSec * dt), err_az);
    const float step_el =
        (fabsf(err_el) < kAngleEpsilonDeg)
            ? 0.0f
            : copysignf(fminf(fabsf(err_el), kElRateDegPerSec * dt), err_el);

    uint8_t cmd2 = 0;
    uint8_t pan_sp = 0;
    uint8_t tilt_sp = 0;

    if (fabsf(step_az) > 0.0f) {
      pan_sp = static_cast<uint8_t>(
          fminf(static_cast<float>(kMaxPanTiltSpeed), fabsf(err_az) * 2.0f));
      if (pan_sp < 1) pan_sp = 1;
      cmd2 |= (step_az > 0.0f) ? kPelcoPanRight : kPelcoPanLeft;
      g_az += step_az;
      while (g_az >= 360.0f) g_az -= 360.0f;
      while (g_az < 0.0f) g_az += 360.0f;
    }

    if (fabsf(step_el) > 0.0f) {
      tilt_sp = static_cast<uint8_t>(
          fminf(static_cast<float>(kMaxPanTiltSpeed), fabsf(err_el) * 2.0f));
      if (tilt_sp < 1) tilt_sp = 1;
      cmd2 |= (step_el > 0.0f) ? kPelcoTiltUp : kPelcoTiltDown;
      g_el += step_el;
      if (g_el < 0.0f) g_el = 0.0f;
      if (g_el > 90.0f) g_el = 90.0f;
    }

    if (cmd2 == 0) {
      pelcoStopOnce();
    } else {
      g_stop_sent = false;
      pelcoSend(0x00, cmd2, pan_sp, tilt_sp);
    }
  }
}

static void sendRprt(WiFiClient& client, int code) {
  client.printf("RPRT %d\n", code);
}

static void fixCommaDecimals(String& s) {
  s.replace(',', '.');
}

static bool parseTwoFloats(const String& args, float& az, float& el) {
  String a = args;
  a.trim();
  fixCommaDecimals(a);
  int sp = a.indexOf(' ');
  if (sp < 0) return false;
  String sa = a.substring(0, sp);
  String sb = a.substring(sp + 1);
  sb.trim();
  int sp2 = sb.indexOf(' ');
  if (sp2 >= 0) sb = sb.substring(0, sp2);
  az = sa.toFloat();
  el = sb.toFloat();
  return true;
}

static bool parseMoveArgs(const String& args, int& dir, int& speed) {
  String a = args;
  a.trim();
  fixCommaDecimals(a);
  int sp = a.indexOf(' ');
  if (sp < 0) return false;
  String s1 = a.substring(0, sp);
  String s2 = a.substring(sp + 1);
  s2.trim();
  s1.trim();
  s1.toUpperCase();

  if (s1 == "LEFT" || s1 == "CCW") dir = kMoveLeft;
  else if (s1 == "RIGHT" || s1 == "CW") dir = kMoveRight;
  else if (s1 == "UP") dir = kMoveUp;
  else if (s1 == "DOWN") dir = kMoveDown;
  else if (s1 == "DOWN_RIGHT" || s1 == "DOWN_CW") dir = kMoveDownRight;
  else if (s1 == "DOWN_LEFT" || s1 == "DOWN_CCW") dir = kMoveDownLeft;
  else if (s1 == "UP_RIGHT" || s1 == "UP_CW") dir = kMoveUpRight;
  else if (s1 == "UP_LEFT" || s1 == "UP_CCW") dir = kMoveUpLeft;
  else
    dir = s1.toInt();

  speed = s2.toInt();
  if (dir == 0) return false;
  if (speed < -1 || speed > 100) return false;
  return true;
}

static void writeDumpState(WiFiClient& client) {
  // Matches Hamlib dump_state / netrotctl_open expectations (rotctl_parse.c).
  client.print("1\n");
  client.printf("%d\n", kHamlibDumpStateModel);
  client.printf("min_az=%lf\n", static_cast<double>(kDumpStateMinAz));
  client.printf("max_az=%lf\n", static_cast<double>(kDumpStateMaxAz));
  client.printf("min_el=%lf\n", static_cast<double>(kDumpStateMinEl));
  client.printf("max_el=%lf\n", static_cast<double>(kDumpStateMaxEl));
  client.print("south_zero=0\n");
  client.print("rot_type=AzEl\n");
  client.print("done\n");
}

static void cmdStop(WiFiClient& client) {
  g_stopped = true;
  g_has_target = false;
  g_move_dir = 0;
  g_move_speed = 0;
  // Explicit stop request: always transmit STOP (even if already stopped),
  // but still avoid spamming STOP continuously in the idle control loop.
  pelcoStop();
  g_stop_sent = true;
  sendRprt(client, kRigOk);
}

static void cmdStopNoReply() {
  g_stopped = true;
  g_has_target = false;
  g_move_dir = 0;
  g_move_speed = 0;
  pelcoStop();
  g_stop_sent = true;
}

static void handleLine(WiFiClient& client, const String& lineIn) {
  String line = lineIn;
  line.trim();
  if (line.length() == 0) return;

  if (line[0] == '#') return;

  logbuf::printf("rotctl: %s\n", line.c_str());

  if (g_estop) {
    // E-stop latched: do not accept any commands on rotctl port.
    sendRprt(client, kRigEnavail);
    return;
  }

  if (line.length() == 1 && (line[0] == 'q' || line[0] == 'Q')) {
    client.stop();
    return;
  }

  String rest;
  char sc = line[0];

  if (sc == '\\' && line.length() > 1) {
    int sp = line.indexOf(' ');
    String name = (sp < 0) ? line.substring(1) : line.substring(1, sp);
    rest = (sp < 0) ? String() : line.substring(sp + 1);
    rest.trim();
    name.trim();

    if (name == "set_pos") {
      float az, el;
      if (!parseTwoFloats(rest, az, el)) {
        sendRprt(client, kRigEinval);
        return;
      }
      az = fmodf(az + 3600.0f, 360.0f);
      if (el < 0.0f) el = 0.0f;
      if (el > 90.0f) el = 90.0f;
      g_move_dir = 0;
      g_target_az = az;
      g_target_el = el;
      g_has_target = true;
      g_stopped = false;
      sendRprt(client, kRigOk);
      return;
    }
    if (name == "get_pos") {
      float az = g_az, el = g_el;
      if (pelcoDQueryPosition(az, el)) {
        g_az = az;
        g_el = el;
      }
      client.printf("%.2f\n%.2f\n", static_cast<double>(az), static_cast<double>(el));
      return;
    }
    if (name == "stop") {
      cmdStop(client);
      return;
    }
    if (name == "move") {
      int dir, speed;
      if (!parseMoveArgs(rest, dir, speed)) {
        sendRprt(client, kRigEinval);
        return;
      }
      if (speed >= 0) g_last_move_speed = speed;
      const int use_spd = (speed < 0) ? g_last_move_speed : speed;
      g_has_target = false;
      g_stopped = false;
      g_move_dir = dir;
      g_move_speed = use_spd;
      sendRprt(client, kRigOk);
      return;
    }
    if (name == "park") {
      g_move_dir = 0;
      g_target_az = kParkAzimuth;
      g_target_el = kParkElevation;
      g_has_target = true;
      g_stopped = false;
      sendRprt(client, kRigOk);
      return;
    }
    if (name == "dump_state") {
      writeDumpState(client);
      return;
    }
    if (name == "dump_caps") {
      sendRprt(client, kRigEnimpl);
      return;
    }
    sendRprt(client, kRigEnavail);
    return;
  }

  switch (sc) {
    case 'P': {
      if (line.length() < 3 || line[1] != ' ') {
        sendRprt(client, kRigEinval);
        return;
      }
      float az, el;
      if (!parseTwoFloats(line.substring(2), az, el)) {
        sendRprt(client, kRigEinval);
        return;
      }
      az = fmodf(az + 3600.0f, 360.0f);
      if (el < 0.0f) el = 0.0f;
      if (el > 90.0f) el = 90.0f;
      g_move_dir = 0;
      g_target_az = az;
      g_target_el = el;
      g_has_target = true;
      g_stopped = false;
      sendRprt(client, kRigOk);
      return;
    }
    case 'p':
      if (line.length() != 1) {
        sendRprt(client, kRigEinval);
        return;
      }
      {
        float az = g_az, el = g_el;
        if (pelcoDQueryPosition(az, el)) {
          g_az = az;
          g_el = el;
        }
        client.printf("%.2f\n%.2f\n", static_cast<double>(az), static_cast<double>(el));
      }
      return;

    case 'S':
      if (line.length() != 1) {
        sendRprt(client, kRigEinval);
        return;
      }
      cmdStop(client);
      return;

    case 'M': {
      if (line.length() < 3 || line[1] != ' ') {
        sendRprt(client, kRigEinval);
        return;
      }
      int dir, speed;
      if (!parseMoveArgs(line.substring(2), dir, speed)) {
        sendRprt(client, kRigEinval);
        return;
      }
      if (speed >= 0) g_last_move_speed = speed;
      const int use_spd = (speed < 0) ? g_last_move_speed : speed;
      g_has_target = false;
      g_stopped = false;
      g_move_dir = dir;
      g_move_speed = use_spd;
      sendRprt(client, kRigOk);
      return;
    }

    case 'K':
      if (line.length() != 1) {
        sendRprt(client, kRigEinval);
        return;
      }
      g_move_dir = 0;
      g_target_az = kParkAzimuth;
      g_target_el = kParkElevation;
      g_has_target = true;
      g_stopped = false;
      sendRprt(client, kRigOk);
      return;

    case 'R': {
      if (line.length() < 3 || line[1] != ' ') {
        sendRprt(client, kRigEinval);
        return;
      }
      int rst = line.substring(2).toInt();
      (void)rst;
      cmdStop(client);
      return;
    }

    case '_':
      if (line.length() != 1) {
        sendRprt(client, kRigEinval);
        return;
      }
      client.printf("%s\n", kRotctlGetInfoModel);
      return;

    case '1':
      if (line.length() != 1) {
        sendRprt(client, kRigEinval);
        return;
      }
      sendRprt(client, kRigEnimpl);
      return;

    default:
      sendRprt(client, kRigEnavail);
      return;
  }
}

static void tcpLoop() {
  WiFiServer server(kRotctldPort);
  server.begin();
  logbuf::printf("rotctld listening on %s:%u\n", WiFi.localIP().toString().c_str(),
                 static_cast<unsigned>(kRotctldPort));

  for (;;) {
    WiFiClient client = server.available();
    if (!client) {
      delay(10);
      continue;
    }
    logbuf::println("client connected");
    String buf;
    while (client.connected()) {
      while (client.available()) {
        char ch = static_cast<char>(client.read());
        if (ch == '\n') {
          handleLine(client, buf);
          buf = "";
        } else if (ch != '\r') {
          buf += ch;
          if (buf.length() > 256) buf.remove(0, buf.length() - 256);
        }
      }
      delay(1);
    }
    client.stop();
    logbuf::println("client disconnected");
  }
}

static void tcpTask(void* /*param*/) {
  tcpLoop();
}

static void httpWriteSimple(WiFiClient& client, const char* status, const char* contentType,
                            const char* body) {
  client.printf("HTTP/1.1 %s\r\n", status);
  client.print("Connection: close\r\n");
  client.printf("Content-Type: %s\r\n", contentType);
  client.printf("Content-Length: %u\r\n", static_cast<unsigned>(strlen(body)));
  client.print("\r\n");
  client.print(body);
}

static void httpWriteProgmem(WiFiClient& client, const char* status, const char* contentType,
                             const char* body) {
  const size_t len = strlen(body);
  client.printf("HTTP/1.1 %s\r\n", status);
  client.print("Connection: close\r\n");
  client.printf("Content-Type: %s\r\n", contentType);
  client.printf("Content-Length: %u\r\n", static_cast<unsigned>(len));
  client.print("\r\n");

  client.write(reinterpret_cast<const uint8_t*>(body), len);
}

static void applyTarget(float az, float el) {
  az = fmodf(az + 3600.0f, 360.0f);
  if (el < 0.0f) el = 0.0f;
  if (el > 90.0f) el = 90.0f;
  g_move_dir = 0;
  g_target_az = az;
  g_target_el = el;
  g_has_target = true;
  g_stopped = false;
}

static bool parseJsonNumber(const String& body, const char* key, float& out) {
  int k = body.indexOf(key);
  if (k < 0) return false;
  int c = body.indexOf(':', k);
  if (c < 0) return false;
  int i = c + 1;
  while (i < (int)body.length() && (body[i] == ' ' || body[i] == '\t' || body[i] == '\r' || body[i] == '\n'))
    i++;
  int j = i;
  while (j < (int)body.length()) {
    char ch = body[j];
    if ((ch >= '0' && ch <= '9') || ch == '-' || ch == '+' || ch == '.' || ch == 'e' || ch == 'E') {
      j++;
      continue;
    }
    break;
  }
  if (j <= i) return false;
  out = body.substring(i, j).toFloat();
  return true;
}

static bool parseJsonString(const String& body, const char* key, String& out) {
  int k = body.indexOf(key);
  if (k < 0) return false;
  int c = body.indexOf(':', k);
  if (c < 0) return false;
  int i = c + 1;
  while (i < (int)body.length() && (body[i] == ' ' || body[i] == '\t' || body[i] == '\r' || body[i] == '\n'))
    i++;
  if (i >= (int)body.length() || body[i] != '"') return false;
  i++;
  int j = body.indexOf('"', i);
  if (j < 0) return false;
  out = body.substring(i, j);
  return true;
}

static String httpReadBody(WiFiClient& client, int contentLength) {
  String body;
  if (contentLength > 0) {
    body.reserve(static_cast<unsigned>(contentLength));
    while (client.connected() && body.length() < contentLength) {
      while (client.available() && body.length() < contentLength) {
        body += static_cast<char>(client.read());
      }
      delay(1);
    }
    return body;
  }

  // Some clients may omit Content-Length for tiny JSON; read whatever is available
  // for a short window.
  const uint32_t deadline = millis() + 50;
  while (client.connected() && millis() < deadline) {
    while (client.available()) {
      body += static_cast<char>(client.read());
    }
    if (!client.available()) delay(1);
  }
  return body;
}

static void httpHandleClient(WiFiClient& client) {
  // Minimal HTTP/1.1 request parse: read first line only (method path version).
  String line = client.readStringUntil('\n');
  line.trim();
  if (line.length() == 0) {
    httpWriteSimple(client, "400 Bad Request", "text/plain; charset=utf-8", "bad request\n");
    return;
  }

  int sp1 = line.indexOf(' ');
  int sp2 = (sp1 >= 0) ? line.indexOf(' ', sp1 + 1) : -1;
  String method = (sp1 >= 0) ? line.substring(0, sp1) : String();
  String path = (sp1 >= 0 && sp2 >= 0) ? line.substring(sp1 + 1, sp2) : String();

  // Drain headers.
  int contentLength = 0;
  while (client.connected()) {
    String h = client.readStringUntil('\n');
    h.trim();
    if (h.length() == 0) break;
    String hu = h;
    hu.toLowerCase();
    if (hu.startsWith("content-length:")) {
      contentLength = h.substring(strlen("Content-Length:")).toInt();
    }
  }

  if (method == "GET" && (path == "/" || path.startsWith("/?"))) {
    httpWriteProgmem(client, "200 OK", "text/html; charset=utf-8", kIndexHtml);
    return;
  }
  if (method == "GET" && path == "/favicon.svg") {
    httpWriteProgmem(client, "200 OK", "image/svg+xml", kFaviconSvg);
    return;
  }

  if (method == "GET" && path == "/api/status") {
    // Lightweight JSON. (No auth, LAN-only assumption.)
    char buf[256];
    const float az = g_az;
    const float el = g_el;
    const int n = snprintf(buf, sizeof(buf),
                           "{\"az\":%.2f,\"el\":%.2f,\"target_az\":%.2f,\"target_el\":%.2f,"
                           "\"has_target\":%s,\"stopped\":%s,\"jogging\":%s,\"estop\":%s}\n",
                           static_cast<double>(az), static_cast<double>(el),
                           static_cast<double>(g_target_az), static_cast<double>(g_target_el),
                           g_has_target ? "true" : "false", g_stopped ? "true" : "false",
                           (g_move_dir != 0) ? "true" : "false", g_estop ? "true" : "false");
    (void)n;
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", buf);
    return;
  }

  if (method == "POST" && path == "/api/estop/on") {
    g_estop = true;
    cmdStopNoReply();
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }
  if (method == "POST" && path == "/api/estop/off") {
    g_estop = false;
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "POST" && path == "/api/stop") {
    cmdStopNoReply();
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "POST" && (path == "/api/step" || path == "/api/goto" || path == "/api/park")) {
    if (g_estop) {
      httpWriteSimple(client, "423 Locked", "application/json; charset=utf-8", "{\"ok\":false,\"error\":\"estop\"}\n");
      return;
    }

    if (path == "/api/park") {
      applyTarget(0.0f, 0.0f);
      httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
      return;
    }

    String body = httpReadBody(client, contentLength);

    if (path == "/api/goto") {
      float az = 0.0f, el = 0.0f;
      if (!parseJsonNumber(body, "\"az\"", az) || !parseJsonNumber(body, "\"el\"", el)) {
        logbuf::printf("http goto bad_json body=%s\n", body.c_str());
        httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"bad_json\"}\n");
        return;
      }
      logbuf::printf("http goto az=%.2f el=%.2f\n", static_cast<double>(az), static_cast<double>(el));
      applyTarget(az, el);
      httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
      return;
    }

    // step: {axis:"az"|"el", dir:+1|-1, step:<deg>}
    float step = 1.0f, dirf = 0.0f;
    bool axisAz = true;
    String axis;
    if (parseJsonString(body, "\"axis\"", axis)) {
      axis.toLowerCase();
      if (axis == "el") axisAz = false;
    }
    (void)parseJsonNumber(body, "\"step\"", step);
    (void)parseJsonNumber(body, "\"dir\"", dirf);
    if (!(dirf > 0.0f || dirf < 0.0f)) {
      httpWriteSimple(client, "400 Bad Request", "application/json; charset=utf-8",
                      "{\"ok\":false,\"error\":\"bad_dir\"}\n");
      return;
    }
    if (step != 1.0f && step != 5.0f && step != 10.0f) step = 1.0f;

    float az = g_az;
    float el = g_el;
    if (pelcoDQueryPosition(az, el)) {
      g_az = az;
      g_el = el;
    }
    if (axisAz) az += (dirf > 0 ? step : -step);
    else el += (dirf > 0 ? step : -step);
    applyTarget(az, el);
    httpWriteSimple(client, "200 OK", "application/json; charset=utf-8", "{\"ok\":true}\n");
    return;
  }

  if (method == "GET" && path.startsWith("/api/log")) {
    // Format: /api/log?since=<cursor>
    uint32_t since = 0;
    int q = path.indexOf('?');
    if (q >= 0) {
      String qs = path.substring(q + 1);
      int p = qs.indexOf("since=");
      if (p >= 0) {
        since = static_cast<uint32_t>(qs.substring(p + 6).toInt());
      }
    }
    static char out[1024];
    uint32_t next = since;
    size_t n = logbuf::readSince(since, out, sizeof(out) - 1, next);
    out[n] = 0;

    // Return as plain text with next cursor header.
    client.printf("HTTP/1.1 200 OK\r\n");
    client.print("Connection: close\r\n");
    client.printf("Content-Type: text/plain; charset=utf-8\r\n");
    client.printf("X-Log-Cursor: %u\r\n", static_cast<unsigned>(next));
    client.printf("Content-Length: %u\r\n", static_cast<unsigned>(strlen(out)));
    client.print("\r\n");
    client.print(out);
    return;
  }

  httpWriteSimple(client, "404 Not Found", "text/plain; charset=utf-8", "not found\n");
}

static void httpTask(void* /*param*/) {
  WiFiServer server(80);
  server.begin();
  logbuf::printf("http listening on %s:%u\n", WiFi.localIP().toString().c_str(),
                 static_cast<unsigned>(80));

  for (;;) {
    WiFiClient client = server.available();
    if (!client) {
      delay(10);
      continue;
    }
    httpHandleClient(client);
    client.stop();
  }
}

void rotator_app_setup() {
  Serial.begin(115200);
  logbuf::init();
  logbuf::println("Starting RS485 Setup");

  g_rs485_mutex = xSemaphoreCreateMutex();

  if (!kRs485AutoDirection) {
    logbuf::println(" -RS485 Pin Based Direction");
    pinMode(kRs485DeRePin, OUTPUT);
    digitalWrite(kRs485DeRePin, LOW);
    logbuf::printf(" -RS485 DE/RE GPIO %d\n", kRs485DeRePin);
  }
  logbuf::printf(" -RS485 Serial Setup UART%lu RX GPIO %d TX GPIO %d @ %lu baud\n",
                 static_cast<unsigned long>(kRsSerialPortNum), kRs485RxPin, kRs485TxPin,
                 static_cast<unsigned long>(kRs485Baud));
  Rs485.begin(kRs485Baud, SERIAL_8N1, kRs485RxPin, kRs485TxPin);

  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  logbuf::printf("WiFi connecting");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    logbuf::printf(".");
  }
  logbuf::printf("\nWiFi OK, IP %s\n", WiFi.localIP().toString().c_str());

  logbuf::println("Start Control Task");
  xTaskCreate(controlTask, "rotctl", 4096, nullptr, 5, nullptr);

  logbuf::println("Start TCP rotctld Task");
  xTaskCreate(tcpTask, "rotctld", 8192, nullptr, 4, nullptr);

  logbuf::println("Start HTTP Task");
  xTaskCreate(httpTask, "http", 8192, nullptr, 3, nullptr);
}

void rotator_app_loop() {}

