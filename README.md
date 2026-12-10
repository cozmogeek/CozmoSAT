# CozmoSAT Rotator (ESP32-S3 + TMC2209)

ESP32-S3 firmware: **WiFi TCP** speaking a **Hamlib rotctld-compatible** protocol on port **4533**, driving dual **TMC2209** steppers (step/dir + UART). A small **HTTP** UI and JSON APIs run on port **80**. Target hardware is **CozmoSAT Rotator v1.00** (`ESP32-S3-WROOM-1U-N16`).

## Build and flash

Requires [PlatformIO](https://platformio.org/). From the project root:

```bash
pio run -t upload
pio device monitor
```

Default serial speed is **115200**. The console is **USB-C CDC** (ESP32-S3 USB Serial/JTAG). TMC UARTs are remapped to the v1.00 pins (AZ 2/44, EL 36/35), so a USB-UART dongle on U0TX/U0RX will stay silent. `platformio.ini` sets `monitor_dtr`/`monitor_rts` to 0 so opening the monitor does not hold EN/boot. Set `upload_port` / `monitor_port` in [`platformio.ini`](platformio.ini) if needed. Unpopulated TMC2209s are OK; UART setup is skipped when a driver does not reply. The WROOM-1U has no PCB antenna — connect U.FL for WiFi.

### WiFi OTA updates

The first flash must use USB. After the controller joins WiFi, upload wirelessly with:

```bash
pio run -e esp32-s3-ota -t upload
```

OTA hostname and password are configured in `platformio.ini` (`OTA_HOSTNAME`,
`OTA_PASSWORD`, `upload_port`, and `--auth`). The current hostname is
`cozmosat-rotator.local`. The motors are stopped and disabled before an update starts.

The Configuration panel also supports browser uploads. Build the USB environment,
then select `.pio/build/esp32-s3/firmware.bin`, enter the same OTA password, and
click **Upload and reboot**. The password is sent over LAN HTTP, so use this only
on a trusted network.

## WiFi

Set `WIFI_SSID`, `WIFI_PASS`, and `OTA_PASSWORD` in [`platformio.ini`](platformio.ini) (placeholders ship in the repo). For machine-local ports and secrets, copy [`platformio.local.ini.example`](platformio.local.ini.example) to `platformio.local.ini` (gitignored) and uncomment `extra_configs` in `platformio.ini`. Do not commit real credentials.

## Hardware (v1.00 PCB)

Pins are the ESP32-S3-WROOM-1U-N16 map in [`include/config.h`](include/config.h):

| Signal | GPIO |
|--------|------|
| AZ STEP / DIR / EN | 42 / 41 / 1 |
| AZ UART TX / RX | 2 / 44 |
| AZ DIAG / reed | 12 / 9 |
| EL STEP / DIR / EN | 37 / 38 / 39 |
| EL UART TX / RX | 36 / 35 |
| EL DIAG | 40 |
| El min (0°) / El max (90°) | 11 / 10 |
| Expansion J13 | 4, 5, 6, 7, 15, 16 |

Each TMC2209 has its own UART and ENN (active-low). Both drivers use UART address **0** (MS1/MS2 low). Microstepping is **1/16**.

**Limit wiring** (GPIO ↔ switch ↔ GND, internal pull-ups): az reed is **NO** (active low); el min/max are **NC** (active high when the stop opens the switch).

## Position model

- **Azimuth:** signed **−270°…+270°**, **0° = north** (center of 540° travel). There is no physical az endstop; jog/home/step hard-stop at the edges. Absolute goto (Hamlib `P` / `/api/goto`) folds out-of-window targets by ±360° (e.g. 300° → −60°) and moves linearly in the window — from +270 that is the long way around, not past +270. Manual force-unwind (±360°) is the only motion allowed past the window.
- Reed (approach from the left) is mechanical index zero. NVS `az_north_offset_deg` is degrees rotated **right** from reed to north.
- **Elevation:** **0°…90°**. Homed on the min switch; max switch aborts upward motion. Explicit home/park and **Goto 0,0** rezero use **home speed el** (default 3°/s, half that within 8° of 0°). Other gotos toward ~0° also cap to that speed; tracking gotos above 8° use **max speed el**.
- Commanding a new non-zero az/el (Hamlib `P` / `/api/goto`) or a continuous move while park/home/0,0-rezero is running **cancels** the home sequence so tracking can take over immediately. Repeated `P 0 0` while already rezeroing is ignored.

## Bring-up

1. Leave **Home on startup** unchecked (default).
2. Use **Test Az ± / El ±** (~5°) and **Invert direction** checkboxes until sense is correct.
3. Run **Cal Az** (reed → 360° → reed). Its measured steps/degree is applied to both axes.
4. Click **Home elevation to 0° endstop**. It seeks the lower switch and sets that position to 0°.
5. Set north offset / park, then **Home**. Enable home-on-boot when ready.

## Hamlib / rotctl

```bash
rotctl -m 2 -r <device_ip>[:4533]
```

`\dump_state` advertises az **−270…270** and el **0…90**.

When remote lock is engaged (web UI **Lock remote**, or `POST /api/remote/lock`), motion commands (`P`/`M`/`K` and long forms) return `RPRT -11`. Position/info/stop still work. Stored in NVS (`rem_lock`) so it survives reboots.

## HTTP API (LAN; no auth)

| Method | Path | Purpose |
|--------|------|---------|
| GET | `/` | Web UI |
| GET | `/api/status` | Pose, limits, config echo |
| GET/POST | `/api/config` | Stepper/ramp/home settings |
| GET | `/api/bookmarks` | Named poses (max 25, NVS `bmarks`) |
| POST | `/api/bookmarks` | `{name,az,el}` create |
| POST | `/api/bookmarks/update` | `{id,name,az,el}` |
| POST | `/api/bookmarks/delete` | `{id}` |
| POST | `/api/goto` | `{az,el}` absolute user pose |
| POST | `/api/step` `/api/stop` | Step / stop |
| POST | `/api/park` | Home azimuth to the reed and elevation to the min endstop, then move to park elevation if needed |
| POST | `/api/home` | Reed + el-min home |
| POST | `/api/cal/az` | Calibrate azimuth steps per degree from one az revolution |
| POST | `/api/el/zero` | Seek the elevation-min endstop and set it to 0° |
| POST | `/api/cal/el/manual/start` `/jog` `/capture90` | Manual 0°→90° elevation calibration workflow |
| POST | `/api/az/unwind` | `{dir:±1}` motor ±360° coax unwrap; ignores ±270 limit; software az follows |
| POST | `/api/az/wrap` | `{dir:±1}` software-only ±360° wrap correction (no move; always allowed if idle) |
| POST | `/api/test/jog` | `{axis,dir}` ~5° direction test |
| POST | `/api/drivers/test` | Non-moving UART/power self-test for each TMC2209 |
| POST | `/api/ota/web` | Raw `.bin` web OTA (`X-OTA-Password` header required) |
| POST | `/api/estop/on` `/api/estop/off` | Soft e-stop (disables drivers) |
| POST | `/api/remote/lock` `/api/remote/unlock` | Block rotctl motion (`RPRT -11`); web UI still works |
| GET | `/api/events` | Persisted notable events (boots, faults); NVS-capped |
| POST | `/api/events/clear` | Clear event history |

## Events (NVS `rotevt`)

Notable conditions are kept in a separate size-capped log (~2 KB) that survives reboot: boot/reset reason, brownout/panic/WDT, stepper init failure, wifi boot failure, E-stop, remote lock, home/cal failures, stalls, OTA errors. Shown in the web UI **Events** panel (not the debug log).

After WiFi connects, SNTP sets the clock (`NTP_TZ`, default America/Los_Angeles). Synced events use `YYYY-MM-DD HH:MM:SS` only after TZ/NTP is configured this boot; earlier events (including boot/reset) use `bootN +uptime` so a retained RTC epoch is never shown as the wrong local day.

Keys include: `az_spd`, `el_spd`, `az_north`, `az_pos`, `el_pos`, `park_az`, `park_el`, `vmax_az`/`el`, `accel_az`/`el`, `home_vaz`/`vel`, `deadband`, `home_boot`, `rezero_00`, `idle_dis`, `az_dir_inv`, `el_dir_inv`, `sg_th_az`/`el`, `irun_az`/`el`, `ihold_az`/`el`, `sprd_az`/`el`, `toff_az`/`el`, `tbl_az`/`el`, `hstrt_az`/`el`, `hend_az`/`el`, `rem_lock`. Older shared keys (`irun`, `ihold`, `spreadcyc`, `toff`, `tbl`, `hstrt`, `hend`) are still read as defaults for both axes. Named bookmarks (up to 25) live in NVS namespace `bmarks`.

Goto **deadband** (default 0.5°, NVS `deadband`, JSON `deadband_deg`, range 0.05…10): while idle, ignore Hamlib/web gotos that are already this close on both axes, and treat a move as arrived. Updates while the motors are running still retarget so tracking can lead. Does not apply to jog/home/cal. With **rezero_on_00** (default on), Hamlib `P 0 0` / web **Go To 0,0** homes az reed then el min (deadband does not suppress that); any later non-zero goto or jog cancels the home so tracking can take over. **Park** (`K` / `/api/park`) always homes the same way.

**Disable drivers when idle** (default **off**, NVS `idle_dis`, JSON `idle_disable_drivers`): when checked, ~400 ms after motion stops ENN is dropped so coils are off (same standstill RFI cut as e-stop, **no hold torque**). Next goto/jog/home re-enables. Leave off if elevation can sag under the antenna load.

**RFI isolate** (`POST /api/drivers/off` / `/api/drivers/on`): force both ENN pins off while step/dir pulses still run (goto/jog/home). Status fields `drivers_enabled` and `drivers_en_hold_off`. E-stop clears the hold. Use to compare ESP32 edge noise vs driver/coil RFI.

TMC2209 UART settings are per axis on dedicated buses (same address **0**). Chopper mode (`GCONF.en_spreadCycle`): **spreadCycle** (default, more torque, more chopping RFI) or **stealthChop** (smoother PWM, usually less VHF/UHF hash). JSON: `use_spreadcycle_az` / `use_spreadcycle_el`. If a module’s SPREAD pin is tied high, UART cannot force stealthChop. **TOFF** (`toff_az`/`toff_el`, 1–15, default 4): off time `NCLK = 12+32×TOFF`; 0 disables the driver. **TBL** (`tbl_az`/`tbl_el`, 16/24/36/54 clocks, default 24). **HSTRT** (`hstrt_az`/`el`, 0–7, default 5) and **HEND** (`hend_az`/`el`, 0–15 = −3…+12, default 0). Run/hold current: `irun_ma_az`/`el`, `ihold_ma_az`/`el`. All take effect on Save. Legacy un-suffixed JSON keys still apply to both axes.

`POST /api/config` accepts `user_az_deg` (−1440…1440) to override the current software azimuth without moving (writes `az_pos`). The web UI exposes this via **Set az**, not the normal config Save.

## Key source files

| File | Role |
|------|------|
| [`src/rotator_app.cpp`](src/rotator_app.cpp) | Rotctl TCP, HTTP, control loop, NVS |
| [`src/stepper_motion.cpp`](src/stepper_motion.cpp) | TMC2209 + FastAccelStepper |
| [`src/limits_home.cpp`](src/limits_home.cpp) | Reed/el limits, home & cal FSM |
| [`include/config.h`](include/config.h) | Pins and defaults |
| [`include/web_ui.h`](include/web_ui.h) | Embedded web UI |
