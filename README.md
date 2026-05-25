# PTS-3050DZ Rotator (ESP32)

ESP32 firmware: **WiFi TCP** speaking a **Hamlib rotctld-compatible** protocol on port **4533**, driving a **Pelco-D** pan/tilt (or compatible) head over **RS485**. A small **HTTP** UI and JSON APIs run on port **80**.

## Build and flash

Requires [PlatformIO](https://platformio.org/). From the project root:

```bash
pio run -t upload
pio device monitor
```

Default serial speed is **115200**. Set `upload_port` / `monitor_port` in [`platformio.ini`](platformio.ini) for your machine if it is not `COM5`.

## WiFi

Set credentials via **`build_flags`** in `platformio.ini` (see `WIFI_SSID` / `WIFI_PASS`) or edit the fallbacks in [`include/config.h`](include/config.h). After boot, check the serial log for the device IP.

## Hardware (RS485)

Configured in `platformio.ini` (example: `TX_PIN`, `RX_PIN`, `AUTO_DIRECTION`). Defaults match **`UART1`** RX/TX GPIOs and **2400 baud** (typical for Pelco). Pelco **device address** and protocol (D vs P) are compile-time constants in [`include/config.h`](include/config.h) (`kPelcoAddress`, `kPelcoProtocol`).

If your transceiver uses a **DE/RE** pin, set `AUTO_DIRECTION` to `false` and set `kRs485DeRePin` in `config.h`.

## Hamlib / rotctl

Compatible with **NET rotctl** (Hamlib model **2**), e.g.:

```bash
rotctl -m 2 -r <device_ip>[:4533]
```

`\dump_state` reports **Hamlib elevation limits** **0°…90°** (standard “above horizon” range). Azimuth limits depend on `az_endstops`:\n+\n+- If `az_endstops=false`: advertise `0°…360°` and allow shortest-path wrapping.\n+- If `az_endstops=true`: advertise `az_min_deg…az_max_deg` and **avoid wrapping through 0°** (useful when you have hard stops near 0/360).\n+\n+Internally, Hamlib elevation wire values are **linearly mapped** to your calibrated **user** span **`el_min`…`el_max`** from NVS (same as the web UI). Position queries use Pelco-D position read when `kPelcoQueryPositionOverRs485` is true.

### Absolute targets vs jog

- **Jog** (Hamlib `M` command, open-loop): the UI “El ±” / az buttons send **velocity-style** moves; estimated az/el are advanced in software between Pelco queries so indicators stay usable.
- **Go-to / step / park** (`P`, `\set_pos`, `K`, `\park`, `/api/goto`, `/api/step`, `/api/park`): **absolute** positioning. For example **`/api/step`** reads the head on the bus, adds your step size to the reported az or el, and sets that as the **target**. The control loop drives toward the target using **only RS485-reported** az/el for error (not a fast open-loop integrator), so a **+10°** step means “move until the reported angle is ~10° higher,” not “bump for a short time.”

### Tracking speed tuning (GoTo/Step/Park)

Absolute tracking computes Pelco pan/tilt speeds from the current error:

- `pan_speed ≈ clamp(1..track_max_pan, abs(az_err) * track_kp_pan)`
- `tilt_speed ≈ clamp(1..track_max_tilt, abs(el_err) * track_kp_tilt)`

Some heads have a deadband where very low commanded speeds do not move the mechanism. If it slows down ~2–4° away and never catches up, raise `track_min_pan` / `track_min_tilt` (e.g. **6–12**) so tracking continues to push through the last few degrees.

Defaults are conservative. If GoTo/Step/Park feels slow or always a few degrees behind, increase `track_max_pan` / `track_max_tilt` first (e.g. **55**), then increase `track_kp_pan` / `track_kp_tilt` (e.g. **4.0**) until it feels responsive without overshoot.

### Tracking failsafe timeout

If the target remains far away (more than ~2°) and the reported position is not changing, the controller will stop after `failsafe_no_progress_ms` to avoid grinding into a hard stop or a jam. Default is **4000 ms**. If your head starts moving slowly or position reports come in late, increase this (e.g. 8000–12000 ms).

## Elevation: user space vs Pelco

The head reports **device tilt** (`el_device`). Your **user / antenna elevation** is:

`el_user = scale * el_device + offset_deg`

`scale` is **+1** or **−1**. `el_device` already includes the compile-time sign flip [`kPelcoTiltPositionPositiveIsDown`](include/config.h) for Pelco “positive counts mean down” vs “up”.

**HTTP** (`/api/status`, **`/api/goto`**, step/park) and the **control loop** use **el_user** (and azimuth 0…360°).\n+\n+**Azimuth end-stops:** if `az_endstops=true`, absolute tracking is constrained to `az_min_deg…az_max_deg` and the controller will choose a direction that **does not wrap through 0°** (so it won’t run into hard stops near 0/360). If `az_endstops=false`, it uses shortest-path wrap behavior.\n+\n+**Azimuth offset / dead-zone placement:** `az_offset_deg` shifts the *displayed and commanded* azimuth everywhere (web UI, `/api/status`, rotctl `p`/`P`, and `\\dump_state`). Conceptually:\n+\n+- `user_az = wrap0to360(raw_az + az_offset_deg)`\n+- `raw_az = wrap0to360(user_az - az_offset_deg)`\n+\n+Use this to place the non-wrappable dead zone (endstops) where it best fits your antenna’s view of the sky.\n+\n+**`rotctl` `p` / `\\get_pos` / `P` / `\\set_pos`** use **Hamlib elevation 0…90°** on the wire: **`0`** maps to **`el_min`**, **`90`** to **`el_max`**, linearly—so rotctl never reports negative elevation. Example: **`el_min = −20`**, **`el_max = 70`** (span 90°) → **user 0°** is **`el_hamlib = (0 − (−20)) / (70 − (−20)) × 90 = 20°`**. Defaults for scale, offset, user limits, park pose, az end-stops, az offset, and tilt inversion are in `config.h` / **NVS** (see below).

**Implied Pelco tilt** (degrees) for a commanded user angle: `el_device ≈ scale * (el_user - offset)` when `|scale| = 1`. The serial log line from **`applyTarget`** prints `el_user` and this implied `el_device` for debugging.

If **`el_scale`** does not fix **park / goto direction** (up on the wire moves the head opposite what position queries expect), set **`tilt_cmd_invert`** via `POST /api/config` (`true` / `false` or `1` / `0`). That **only swaps Pelco tilt up vs down on the wire**; position feedback is unchanged—use when the driver’s “tilt up” bit drives your mechanics the wrong way.

**Park** targets (`K`, `\\park`, `POST /api/park`) use **NVS** **`park_az`**, **`park_el`** (user degrees), defaulting to [`kParkAzimuth`](include/config.h) / [`kParkElevation`](include/config.h). Set them over HTTP so “Park” goes to your real mechanical home, not an arbitrary user 0.

### Calibration tip

If **user 0°** should match a specific **physical** attitude (e.g. “lens full up” on the PTZ is **not** your antenna horizon), use **scale** and **offset** so that at your chosen **antenna reference** pose, the reported **`el`** is **0°** (or whatever you want on the dial).

1. Try **`el_scale: -1`** if user vs device looks mirrored.
2. Tune **`el_offset_deg`** using one **known** physical attitude and `GET /api/status`.
3. Set **`el_min_deg` / `el_max_deg`** to the safe **user** arc.
4. If **motion** still goes the wrong way while **position readout** looks right, toggle **`tilt_cmd_invert`** (see above) or check [`kPelcoTiltPositionPositiveIsDown`](include/config.h).
5. Set **`park_az_deg` / `park_el_deg`** in NVS so **Park** matches your mechanical home.

## HTTP API (LAN; no authentication)

| Method | Path | Purpose |
|--------|------|---------|
| GET | `/` | Web UI |
| GET | `/api/status` | JSON: pose, targets, estop, calibration echo (**`tilt_cmd_invert`**, **`park_az_deg`**, **`park_el_deg`**, …) |
| GET | `/api/config` | Full NVS calibration including **`tilt_cmd_invert`**, **`park_az_deg`**, **`park_el_deg`** |
| POST | `/api/config` | Optional keys: `el_scale`, `el_offset_deg`, `el_min_deg`, `el_max_deg`, **`tilt_cmd_invert`**, **`park_az_deg`**, **`park_el_deg`**, … |
| POST | `/api/goto` | JSON **`"az":`**, **`"el":`** — **absolute user** az/el (strict keys so `el_min_deg` cannot steal `"el"`). |
| POST | `/api/step`, `/api/park`, `/api/stop` | Step / park / stop (motion blocked when e-stop engaged) |
| POST | `/api/az/stop/right` | Calibrate az offset + az_min at the right stop (`{display_az, margin_deg}`) |
| POST | `/api/az/stop/left` | Calibrate az_max at the left stop (`{margin_deg}`) |
| POST | `/api/az/zero` | Make current position read az=0 (shifts `az_offset_deg` and also shifts `az_min/az_max`) |

Example:

```bash
curl -X POST http://<ip>/api/config -H "Content-Type: application/json" \
  -d "{\"el_scale\":-1,\"el_offset_deg\":0,\"el_min_deg\":-20,\"el_max_deg\":70}"
```

### Azimuth endstop calibration (recommended flow)

1. Set `az_endstops` to true.\n+2. Jog to the **right** mechanical stop.\n+3. Choose the azimuth you want that stop to read (e.g. type it into the Go To azimuth field) and click **Set Right Stop**. This sets `az_offset_deg` and `az_min_deg` (with margin).\n+4. Jog to the **left** mechanical stop.\n+5. Click **Set Left Stop**. This sets `az_max_deg` (with margin).\n+\n+Now absolute tracking will stay within `az_min_deg..az_max_deg` and won’t try to cross the dead zone.

### Set azimuth zero (quick re-zero)

If you want whatever the current physical azimuth is to become **0°**, use **Set Azimuth Zero** (or `POST /api/az/zero`). This adjusts `az_offset_deg` and also shifts `az_min_deg/az_max_deg` by the same amount so the physical endstop window stays the same.

**NVS namespace:** `rotcfg`. Keys include: `el_scale`, `el_off`, `el_min`, `el_max`, **`tilt_inv`**, **`park_az`**, **`park_el`**, **`az_endstops`**, **`az_min`**, **`az_max`**, **`az_off`**, **`trk_max_p`**, **`trk_max_t`**, **`trk_kp_p`**, **`trk_kp_t`**, **`trk_min_p`**, **`trk_min_t`**.

`POST /api/config` is accepted **even under e-stop** so limits and offset can be fixed without releasing motion.

**Web UI:** The calibration inputs are **not** overwritten on every `/api/status` poll (that would erase edits every ~300 ms). They are filled **once** after the first successful status fetch when the page loads, or whenever you click **Load from device** (uses `GET /api/config`).

**Park:** Before starting a park move (`K`, `\park`, `POST /api/park`), the firmware **queries Pelco position** when possible and refreshes `g_az` / `g_el` in **user** space (same as step buttons). That way tilt error and direction use the calibrated scale/offset; skipping this left stale internal elevation and could drive the wrong way compared to jog/goto.

## Security note

The web and rotctl interfaces are intended for **trusted LAN** use. There is **no login**; anyone who can reach the IP can send motion and calibration commands.

## Key source files

| File | Role |
|------|------|
| [`src/rotator_app.cpp`](src/rotator_app.cpp) | Rotctl TCP, HTTP, control loop, Pelco I/O, NVS calibration |
| [`include/config.h`](include/config.h) | WiFi, RS485, Pelco, default elevation mapping, rates |
| [`include/web_ui.h`](include/web_ui.h) | Embedded web UI (HTML/JS) |
