#pragma once

// Minimal single-file UI served from flash.

static const char kIndexHtml[] = R"HTML(
<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8" />
  <meta name="viewport" content="width=device-width, initial-scale=1" />
  <title>CozmoSAT Rotator</title>
  <link rel="icon" type="image/png" href="/favicon.png" />
  <style>
    :root {
      --bg:#070c16; --card:#121a2b; --text:#e8eefc; --muted:#93a0bf;
      --accent:#4da3ff; --danger:#ff4d6d; --ok:#3ddc97; --line:#24324d;
    }
    * { box-sizing: border-box; }
    body { margin:0; font-family: ui-sans-serif, system-ui, Segoe UI, sans-serif; background:var(--bg); color:var(--text); }
    .wrap { max-width:1080px; margin:0 auto; padding:16px; }
    .card { background:var(--card); border:1px solid var(--line); border-radius:14px; padding:14px; margin-bottom:12px; }
    h1 { font-size:1.15rem; margin:0; }
    h2 { font-size:0.95rem; margin:0 0 10px; color:var(--muted); font-weight:600; }
    .brand { display:flex; align-items:center; gap:10px; }
    .brand-logo { width:40px; height:40px; display:block; flex-shrink:0; background:transparent; }
    .kpi { display:flex; gap:8px; align-items:center; flex-wrap:wrap; margin-left:auto; }
    .hdr { display:flex; gap:10px; align-items:center; flex-wrap:wrap; }
    .pill { display:inline-flex; align-items:center; gap:6px; background:#0c1424; border:1px solid var(--line); border-radius:999px; padding:4px 10px; font-size:0.85rem; }
    .dot { width:8px; height:8px; border-radius:50%; background:var(--muted); }
    .dot.ok { background:var(--ok); }
    .dot.bad { background:var(--danger); }
    .lim { width:10px; height:10px; border-radius:50%; background:#4a5568; border:1px solid #2a3548; flex-shrink:0; }
    .lim.on { background:var(--danger); border-color:#ff8094; box-shadow:0 0 6px rgba(255,77,109,.55); }
    .btn { background:#1a2740; color:var(--text); border:1px solid var(--line); border-radius:10px; padding:8px 12px; cursor:pointer; }
    .btn:hover { border-color:var(--accent); }
    .btn.primary { background:#15355f; border-color:#2b6cb0; }
    .btn.danger { background:#3a1520; border-color:#8b2942; color:#ffd5de; }
    .btn.icon { padding:6px 10px; }
    .btn:disabled { opacity:0.45; cursor:not-allowed; }
    .estop { width:52px; height:52px; border-radius:50%; border:2px solid #ff4d6d; background:#5a1020; color:#fff; font-weight:700; font-size:0.7rem; cursor:pointer; }
    .row { display:grid; grid-template-columns:1.2fr 0.8fr; gap:12px; }
    @media (max-width:900px) { .row { grid-template-columns:1fr; } }
    .sky-wrap { display:flex; flex-direction:column; align-items:center; gap:8px; }
    .sky-svg { width:min(100%,320px); height:auto; cursor:crosshair; touch-action:none; }
    .sky-dome { fill:url(#skyGrad); stroke:#3a4d73; stroke-width:1; }
    .sky-axis { stroke:#2a3a58; stroke-width:1; }
    .sky-lbl { fill:var(--muted); font-size:10px; }
    .sky-beam { stroke:var(--accent); stroke-width:2; }
    .sky-pos { fill:var(--accent); }
    .sky-tgt { stroke:var(--ok); stroke-width:1.5; stroke-dasharray:4 3; }
    .sky-tgt-dot { fill:var(--ok); }
    .muted { color:var(--muted); font-size:0.85rem; }
    input[type=number], input[type=text], input[type=password], input[type=file], select {
      width:100%; background:#0c1424; color:var(--text); border:1px solid var(--line);
      border-radius:8px; padding:8px; margin-top:4px;
    }
    select { color-scheme: dark; }
    .grid2 { display:grid; grid-template-columns:1fr 1fr; gap:10px; }
    .cfgAxes { display:grid; grid-template-columns:1fr 1fr; gap:12px; }
    .axisCol { border:1px solid var(--line); border-radius:12px; padding:10px; background:#0c1424; }
    .axisCol h2 { margin:0 0 8px; color:var(--text); }
    .axisFields { display:grid; grid-template-columns:1fr 1fr; gap:8px 10px; }
    #cfgPanel .axisFields input[type=number],
    #cfgPanel .axisFields select,
    #cfgPanel .cfgShared input[type=number] {
      width:7rem; max-width:100%; padding:4px 6px; margin-top:3px;
    }
    .span2 { grid-column:1 / -1; }
    .cfgShared { display:grid; grid-template-columns:repeat(4, minmax(0,1fr)); gap:8px 10px; margin-top:12px; }
    @media (max-width:900px) {
      .cfgAxes { grid-template-columns:1fr; }
      .cfgShared { grid-template-columns:1fr 1fr; }
    }
    .controls { display:grid; grid-template-columns:repeat(3,1fr); gap:8px; max-width:240px; margin:0 auto; }
    .spacer { visibility:hidden; }
    .steps { display:flex; gap:8px; flex-wrap:wrap; align-items:center; }
    label.pill { cursor:pointer; }
    .tabs { display:flex; gap:4px; border-bottom:1px solid var(--line); margin:-14px -14px 14px; padding:10px 14px 0; }
    .tab { background:transparent; color:var(--muted); border:1px solid transparent; border-bottom:none; border-radius:10px 10px 0 0; padding:8px 14px; cursor:pointer; font:inherit; }
    .tab.active { background:#0c1424; color:var(--text); border-color:var(--line); }
    .tabPanel { display:none; }
    .tabPanel.active { display:block; }
    .bmBar { display:flex; gap:10px; align-items:center; flex-wrap:wrap; margin-bottom:10px; }
    .bmTable { width:100%; border-collapse:collapse; font-size:0.9rem; }
    .bmTable th { text-align:left; color:var(--muted); font-weight:600; padding:6px 8px; border-bottom:1px solid var(--line); }
    .bmTable td { padding:8px; border-bottom:1px solid var(--line); vertical-align:middle; }
    .bmTable .bmActs { display:flex; gap:6px; flex-wrap:wrap; }
    .modal { position:fixed; inset:0; background:rgba(0,0,0,.55); display:none; align-items:center; justify-content:center; z-index:40; padding:16px; }
    .modal.open { display:flex; }
    .modalCard { background:var(--card); border:1px solid var(--line); border-radius:14px; padding:16px; width:min(440px,100%); }
    .modalCard h2 { margin-bottom:12px; color:var(--text); }
    #log { font-family:ui-monospace,Consolas,monospace; font-size:12px; white-space:pre-wrap; max-height:540px; overflow:auto; background:#0a101c; border-radius:8px; padding:8px; border:1px solid var(--line); }
    body.cfg-open #log { max-height:180px; }
    #events { font-family:ui-monospace,Consolas,monospace; font-size:12px; white-space:pre-wrap; max-height:220px; overflow:auto; background:#120a10; border-radius:8px; padding:8px; border:1px solid #5a2a3a; color:#ffd5de; }
    .eventsHdr { display:flex; align-items:center; gap:10px; flex-wrap:wrap; margin-bottom:10px; }
    .eventsHdr h2 { margin:0; flex:1; }
  </style>
</head>
<body>
  <div class="wrap">
    <div class="card hdr">
      <div class="brand">
        <img class="brand-logo" src="/favicon.png" width="40" height="40" alt="" />
        <h1>CozmoSAT Rotator</h1>
      </div>
      <div class="kpi">
        <div class="pill"><span id="connDot" class="dot bad"></span><span id="connText">Connecting…</span></div>
        <div class="pill" title="Azimuth reed switch"><span id="limReed" class="lim"></span><span class="muted">Reed</span></div>
        <div class="pill" title="Elevation min (0°) endstop"><span id="limElMin" class="lim"></span><span class="muted">El min</span></div>
        <div class="pill"><span class="muted">E-Stop</span>&nbsp;<strong id="estopState">UNKNOWN</strong></div>
        <button id="estopBtn" class="estop" title="Engage E-Stop">STOP</button>
        <button id="estopRelease" class="btn">Release</button>
        <div class="pill" title="When locked, Hamlib/rotctl motion is NACKed; web UI still works"><span class="muted">Remote</span>&nbsp;<strong id="remoteLockState">—</strong></div>
        <button id="remoteLockBtn" class="btn" title="Block rotctl motion (web UI stays usable)">Lock remote</button>
        <button id="remoteUnlockBtn" class="btn" title="Allow rotctl motion again">Unlock</button>
      </div>
    </div>

    <div class="row">
      <div class="card">
        <h2>Sky view</h2>
        <div class="sky-wrap">
          <svg id="skySvg" class="sky-svg" viewBox="0 0 220 220" role="img">
            <defs>
              <radialGradient id="skyGrad" cx="50%" cy="50%" r="50%">
                <stop offset="0%" stop-color="rgba(77,163,255,.22)"/>
                <stop offset="70%" stop-color="rgba(15,23,48,.6)"/>
                <stop offset="100%" stop-color="rgba(7,12,22,.95)"/>
              </radialGradient>
            </defs>
            <circle class="sky-dome" cx="110" cy="110" r="98"/>
            <g id="skyElRings"></g>
            <line class="sky-axis" x1="110" y1="12" x2="110" y2="208"/>
            <line class="sky-axis" x1="12" y1="110" x2="208" y2="110"/>
            <text class="sky-lbl" x="110" y="8" text-anchor="middle">N</text>
            <text class="sky-lbl" x="212" y="114" text-anchor="end">E</text>
            <text class="sky-lbl" x="110" y="218" text-anchor="middle">S</text>
            <text class="sky-lbl" x="8" y="114" text-anchor="start">W</text>
            <line id="skyBeam" class="sky-beam" x1="110" y1="110" x2="110" y2="110"/>
            <circle id="skyPos" class="sky-pos" cx="110" cy="110" r="6"/>
            <line id="skyTgtBeam" class="sky-tgt" x1="110" y1="110" x2="110" y2="110"/>
            <circle id="skyTgt" class="sky-tgt-dot" cx="110" cy="110" r="5" visibility="hidden"/>
          </svg>
          <div class="sky-readout">
            <span class="muted">Az</span> <strong id="azVal">--</strong><span class="muted">°</span>
            <span class="muted">El</span> <strong id="elVal">--</strong><span class="muted">°</span>
            <span class="muted" id="homeInfo"></span>
          </div>
        </div>
        <div class="grid2" style="margin-top:12px">
          <div>
            <div class="muted">Azimuth (−270…270)</div>
            <input id="gotoAz" type="number" step="0.1" placeholder="0.0" />
          </div>
          <div>
            <div class="muted">Elevation (0…90)</div>
            <input id="gotoEl" type="number" step="0.1" min="0" max="90" placeholder="0" />
          </div>
        </div>
        <div style="display:flex;gap:10px;margin-top:12px">
          <button id="gotoBtn" class="btn primary" style="flex:1">Go To</button>
          <button id="parkBtn" class="btn" style="flex:1">Park &amp; re-zero</button>
        </div>
      </div>

      <div class="card">
        <h2>Manual step</h2>
        <div class="steps" style="margin-bottom:12px">
          <label class="pill"><input type="radio" name="step" value="1" checked />1°</label>
          <label class="pill"><input type="radio" name="step" value="5" />5°</label>
          <label class="pill"><input type="radio" name="step" value="10" />10°</label>
          <button id="stopBtn" class="btn danger" style="margin-left:auto">Stop</button>
        </div>
        <div class="controls">
          <span class="spacer">.</span>
          <button id="upBtn" class="btn primary">El +</button>
          <span class="spacer">.</span>
          <button id="leftBtn" class="btn primary">Az −</button>
          <span class="spacer">.</span>
          <button id="rightBtn" class="btn primary">Az +</button>
          <span class="spacer">.</span>
          <button id="downBtn" class="btn primary">El −</button>
          <span class="spacer">.</span>
        </div>
      </div>
    </div>

    <div class="card" id="cfgPanel">
      <div class="tabs" role="tablist">
        <button type="button" class="tab active" id="tabSettings" data-tab="settings">Settings</button>
        <button type="button" class="tab" id="tabBookmarks" data-tab="bookmarks">Bookmarks</button>
      </div>
      <div id="panelSettings" class="tabPanel active">
      <h2>Configuration</h2>
      <div style="display:flex;flex-wrap:wrap;gap:8px;margin-bottom:12px">
        <div class="pill">AZ driver: <strong id="tmcAzState">not tested</strong></div>
        <div class="pill">EL driver: <strong id="tmcElState">not tested</strong></div>
        <button id="testDriversBtn" class="btn">Test driver communication</button>
      </div>
      <div class="cfgAxes">
        <div class="axisCol">
          <h2>Azimuth</h2>
          <div class="axisFields">
            <div><div class="muted">Max speed</div><input id="cfgVmaxAz" type="number" step="0.1" /></div>
            <div><div class="muted">Accel</div><input id="cfgAccelAz" type="number" step="0.1" /></div>
            <div><div class="muted">Home speed</div><input id="cfgHomeAz" type="number" step="0.1" /></div>
            <div><div class="muted">Steps/deg</div><input id="cfgAzSpd" type="number" step="0.001" /></div>
            <div><div class="muted">StallGuard</div><input id="cfgSgAz" type="number" step="1" min="0" max="255" /></div>
            <div><div class="muted">Run mA</div><input id="cfgIrunAz" type="number" step="10" /></div>
            <div><div class="muted">Hold mA</div><input id="cfgIholdAz" type="number" step="10" /></div>
            <div><div class="muted">TOFF</div><input id="cfgToffAz" type="number" step="1" min="1" max="15" /></div>
            <div><div class="muted">HSTRT</div><input id="cfgHstrtAz" type="number" step="1" min="0" max="7" /></div>
            <div><div class="muted">HEND</div><input id="cfgHendAz" type="number" step="1" min="0" max="15" /></div>
            <div>
              <div class="muted">TBL</div>
              <select id="cfgTblAz">
                <option value="16">16</option>
                <option value="24" selected>24</option>
                <option value="36">36</option>
                <option value="54">54</option>
              </select>
            </div>
            <div style="display:flex;align-items:end"><label class="pill"><input id="cfgAzInv" type="checkbox" /> Invert dir</label></div>
            <div class="span2">
              <div class="muted">Chopper</div>
              <div class="steps" style="margin-top:4px">
                <label class="pill"><input type="radio" name="cfgChopAz" value="spreadcycle" checked />spreadCycle</label>
                <label class="pill"><input type="radio" name="cfgChopAz" value="stealthchop" />stealthChop</label>
              </div>
            </div>
          </div>
        </div>
        <div class="axisCol">
          <h2>Elevation</h2>
          <div class="axisFields">
            <div><div class="muted">Max speed</div><input id="cfgVmaxEl" type="number" step="0.1" /></div>
            <div><div class="muted">Accel</div><input id="cfgAccelEl" type="number" step="0.1" /></div>
            <div><div class="muted">Home speed</div><input id="cfgHomeEl" type="number" step="0.1" /></div>
            <div><div class="muted">Steps/deg</div><input id="cfgElSpd" type="number" step="0.001" /></div>
            <div><div class="muted">StallGuard</div><input id="cfgSgEl" type="number" step="1" min="0" max="255" /></div>
            <div><div class="muted">Run mA</div><input id="cfgIrunEl" type="number" step="10" /></div>
            <div><div class="muted">Hold mA</div><input id="cfgIholdEl" type="number" step="10" /></div>
            <div><div class="muted">TOFF</div><input id="cfgToffEl" type="number" step="1" min="1" max="15" /></div>
            <div><div class="muted">HSTRT</div><input id="cfgHstrtEl" type="number" step="1" min="0" max="7" /></div>
            <div><div class="muted">HEND</div><input id="cfgHendEl" type="number" step="1" min="0" max="15" /></div>
            <div>
              <div class="muted">TBL</div>
              <select id="cfgTblEl">
                <option value="16">16</option>
                <option value="24" selected>24</option>
                <option value="36">36</option>
                <option value="54">54</option>
              </select>
            </div>
            <div style="display:flex;align-items:end"><label class="pill"><input id="cfgElInv" type="checkbox" /> Invert dir</label></div>
            <div class="span2">
              <div class="muted">Chopper</div>
              <div class="steps" style="margin-top:4px">
                <label class="pill"><input type="radio" name="cfgChopEl" value="spreadcycle" checked />spreadCycle</label>
                <label class="pill"><input type="radio" name="cfgChopEl" value="stealthchop" />stealthChop</label>
              </div>
            </div>
          </div>
        </div>
      </div>
      <div class="muted" style="margin-top:8px">UART per stepper on Save. stealthChop often skips under load (especially elevation). TOFF 1–15 (0 disables). TBL blank clocks; HSTRT 0–7; HEND 0–15 (−3…+12).</div>
      <div class="cfgShared">
        <div><div class="muted">North offset</div><input id="cfgNorth" type="number" step="0.1" /></div>
        <div><div class="muted">Park elevation</div>
          <input id="cfgParkAz" type="hidden" />
          <input id="cfgParkEl" type="number" step="0.1" />
        </div>
        <div><div class="muted">Goto deadband</div><input id="cfgDeadband" type="number" step="0.05" min="0.05" max="10" /></div>
        <div>
          <div class="muted">Current az (no move)</div>
          <div style="display:flex;gap:6px;align-items:center">
            <input id="cfgUserAz" type="number" step="0.1" min="-1440" max="1440" />
            <button id="cfgSetAzBtn" class="btn" type="button">Set</button>
          </div>
        </div>
      </div>
      <div class="muted" style="margin-top:6px">Deadband: idle gotos closer than this on both axes are ignored (stops tracking twitch / RFI). Default 0.5°. In-motion updates still retarget.</div>
      <div style="margin-top:10px;display:flex;flex-wrap:wrap;gap:12px;align-items:center">
        <label class="pill"><input id="cfgHomeBoot" type="checkbox" /> Home on startup</label>
        <label class="pill" title="Hamlib P 0 0 and web Go To 0,0 home az reed then el min. Cancelled if any other goto/jog arrives."><input id="cfgRezero00" type="checkbox" /> Re-zero on Goto 0°,0° (Hamlib + web)</label>
        <label class="pill" title="~0.4s after motion stops, drops ENN (no hold current). Cuts standstill RFI like e-stop. Leave unchecked if the antennas can back-drive elevation."><input id="cfgIdleDis" type="checkbox" /> Disable drivers when idle (no hold)</label>
      </div>
      <div style="margin-top:12px;display:flex;flex-wrap:wrap;gap:8px">
        <button id="cfgLoadBtn" class="btn">Load</button>
        <button id="cfgSaveBtn" class="btn primary">Save</button>
        <button id="homeBtn" class="btn primary">Home</button>
        <button id="calAzBtn" class="btn">Cal Az (360° reed)</button>
        <button id="zeroAzBtn" class="btn">Home azimuth to 0° reed</button>
        <button id="zeroElBtn" class="btn">Home elevation to 0° endstop</button>
      </div>
      <div style="margin-top:16px;padding-top:12px;border-top:1px solid var(--line)">
        <h2>Manual elevation calibration</h2>
        <div class="muted">Home to 0°, use the selected 1°/5°/10° step size above to jog to the physical 90° position, then capture it. Calibration jogs may move above or below the old calculated 90°.</div>
        <div style="margin-top:10px;display:flex;flex-wrap:wrap;gap:8px;align-items:center">
          <button id="manualElCalStart" class="btn">1. Home elevation to 0°</button>
          <button id="manualElCalDown" class="btn">El −</button>
          <button id="manualElCalUp" class="btn">El +</button>
          <button id="manualElCalCapture" class="btn primary">2. Set current position as 90°</button>
          <span id="manualElCalStatus" class="muted"></span>
        </div>
      </div>
      <div style="margin-top:12px">
        <div class="muted" style="margin-bottom:6px">Direction test (~5° jogs)</div>
        <div style="display:flex;flex-wrap:wrap;gap:8px">
          <button id="testAzMinus" class="btn">Test Az −</button>
          <button id="testAzPlus" class="btn">Test Az +</button>
          <button id="testElMinus" class="btn">Test El −</button>
          <button id="testElPlus" class="btn">Test El +</button>
        </div>
      </div>
      <div style="margin-top:12px;padding-top:12px;border-top:1px solid var(--line)">
        <h2>RFI isolate (ENN)</h2>
        <div class="muted">
          Force both driver enable pins off while goto/jog/home still emit step/dir pulses.
          Dish will not move with coils off — use to see if RFI is ESP32 edges vs driver/coil current.
          E-stop clears the hold. Leave “Disable drivers when idle” unchecked during the test.
        </div>
        <div style="margin-top:10px;display:flex;flex-wrap:wrap;gap:8px;align-items:center">
          <button id="driversOffBtn" class="btn danger" type="button">Disable drivers (EN off)</button>
          <button id="driversOnBtn" class="btn" type="button">Enable drivers (EN on)</button>
          <span class="pill"><span class="muted">EN</span>&nbsp;<strong id="driversEnState">?</strong></span>
        </div>
      </div>
      <div style="margin-top:12px">
        <div class="muted" style="margin-bottom:6px">
          Coax wrap: motor unwind turns ±360° and ignores the ±270 travel limit (az follows the motor).
          Software shift changes the reading ±360° with no move (e.g. −318→+42).
        </div>
        <div style="display:flex;flex-wrap:wrap;gap:8px">
          <button id="unwindAzMinus" class="btn">Unwind motor −360°</button>
          <button id="unwindAzPlus" class="btn">Unwind motor +360°</button>
          <button id="wrapAzMinus" class="btn">Shift az −360° (no move)</button>
          <button id="wrapAzPlus" class="btn">Shift az +360° (no move)</button>
        </div>
      </div>
      <div style="margin-top:16px;padding-top:12px;border-top:1px solid var(--line)">
        <h2>Firmware update</h2>
        <div class="muted">Select the PlatformIO <code>firmware.bin</code>. Motion stops and the drivers disable before flashing.</div>
        <div class="grid2" style="margin-top:8px">
          <div><div class="muted">Firmware file</div><input id="otaFile" type="file" accept=".bin,application/octet-stream" /></div>
          <div><div class="muted">OTA password</div><input id="otaPassword" type="password" autocomplete="current-password" /></div>
        </div>
        <div style="display:flex;gap:10px;align-items:center;margin-top:10px">
          <button id="otaUploadBtn" class="btn danger">Upload and reboot</button>
          <span id="otaStatus" class="muted"></span>
        </div>
      </div>
      </div>
      <div id="panelBookmarks" class="tabPanel">
        <div class="bmBar">
          <button id="bmNewBtn" class="btn primary" type="button">New bookmark</button>
          <span class="muted" id="bmCount">0 / 25</span>
        </div>
        <div class="muted" style="margin-bottom:10px">Named az/el poses stored in NVS (up to 25). Go sends a normal goto.</div>
        <div id="bmEmpty" class="muted">No bookmarks yet.</div>
        <table class="bmTable" id="bmTable" style="display:none">
          <thead>
            <tr><th>Name</th><th>Az</th><th>El</th><th></th></tr>
          </thead>
          <tbody id="bmBody"></tbody>
        </table>
      </div>
    </div>
    <div id="bmDlg" class="modal">
      <div class="modalCard">
        <h2 id="bmDlgTitle">New bookmark</h2>
        <div><div class="muted">Name</div><input id="bmName" type="text" maxlength="24" placeholder="e.g. Moon" /></div>
        <div class="grid2" style="margin-top:10px">
          <div><div class="muted">Azimuth</div><input id="bmAz" type="number" step="0.1" min="-270" max="270" /></div>
          <div><div class="muted">Elevation</div><input id="bmEl" type="number" step="0.1" min="0" max="90" /></div>
        </div>
        <div style="margin-top:10px">
          <button id="bmUseCurBtn" class="btn" type="button">Use current position</button>
        </div>
        <div style="display:flex;gap:8px;justify-content:flex-end;margin-top:14px">
          <button id="bmDlgCancel" class="btn" type="button">Cancel</button>
          <button id="bmDlgSave" class="btn primary" type="button">Save</button>
        </div>
      </div>
    </div>

    <div class="card">
      <div class="eventsHdr">
        <h2>Events</h2>
        <span class="muted" id="eventsMeta"></span>
        <button id="eventsClearBtn" class="btn" type="button" title="Clear persisted event history">Clear</button>
      </div>
      <div class="muted" style="margin-bottom:8px">Notable boots, faults, and lockouts — saved in NVS (survives reboot; size-capped).</div>
      <div id="events">(loading…)</div>
    </div>

    <div class="card">
      <h2>Debug log</h2>
      <div id="log"></div>
    </div>
  </div>
<script>
const $ = (id) => document.getElementById(id);
let logCursor = 0;
let calibLoaded = false;
const CX=110, CY=110, R=98;

function skyElToRadius(el) {
  const e = Math.max(0, Math.min(90, el));
  return R * (1 - e/90);
}
function skyAzToXY(az, el) {
  // Display: map signed az onto circle; treat −270…270 as bearing with 0=N.
  let a = ((az % 360) + 360) % 360;
  const rad = (a - 90) * Math.PI/180;
  const r = skyElToRadius(el);
  return [CX + r * Math.cos(rad), CY + r * Math.sin(rad)];
}
function xyToAzEl(x, y) {
  const dx = x - CX, dy = y - CY;
  const dist = Math.sqrt(dx*dx + dy*dy);
  let el = 90 * (1 - Math.min(dist, R) / R);
  if (el < 0) el = 0;
  if (el > 90) el = 90;
  let az = Math.atan2(dy, dx) * 180/Math.PI + 90;
  // Prefer signed window when possible: map 0…360 → closest in −270…270.
  az = ((az % 360) + 360) % 360;
  if (az > 270) az -= 360;
  if (az < -270) az = -270;
  if (az > 270) az = 270;
  return [az, el];
}

function drawRings() {
  const g = $("skyElRings");
  g.innerHTML = "";
  [30,60].forEach(el => {
    const r = skyElToRadius(el);
    const c = document.createElementNS("http://www.w3.org/2000/svg","circle");
    c.setAttribute("cx", CX); c.setAttribute("cy", CY); c.setAttribute("r", r);
    c.setAttribute("fill","none"); c.setAttribute("stroke","#2a3a58"); c.setAttribute("stroke-width","1");
    g.appendChild(c);
  });
}
drawRings();

function setMotionDisabled(estop) {
  ["gotoBtn","parkBtn","upBtn","downBtn","leftBtn","rightBtn","homeBtn","calAzBtn","zeroAzBtn","zeroElBtn",
   "manualElCalStart","manualElCalDown","manualElCalUp","manualElCalCapture",
   "testAzMinus","testAzPlus","testElMinus","testElPlus","unwindAzMinus","unwindAzPlus","wrapAzMinus","wrapAzPlus"].forEach(id => {
    const el = $(id); if (el) el.disabled = !!estop;
  });
  document.querySelectorAll(".bmGo").forEach((el) => { el.disabled = !!estop; });
}

const FETCH_MS = 2500;
const POLL_STATUS_MS = 400;
const POLL_LOG_MS = 1000;
const POLL_EVENTS_MS = 2500;
const POLL_MAX_BACKOFF_MS = 20000;
let pollFails = 0;
let statusBusy = false;
let logBusy = false;
let eventsBusy = false;
let lastStatus = {};
let bookmarks = [];
let bookmarkEditId = null;

function fetchWithTimeout(path, opts, ms) {
  const ctrl = new AbortController();
  const t = setTimeout(() => ctrl.abort(), ms || FETCH_MS);
  const init = Object.assign({cache: "no-store"}, opts || {}, {signal: ctrl.signal});
  return fetch(path, init).finally(() => clearTimeout(t));
}

function nextPollDelay(baseMs) {
  if (document.hidden) return POLL_MAX_BACKOFF_MS;
  if (pollFails <= 0) return baseMs;
  return Math.min(POLL_MAX_BACKOFF_MS, baseMs * Math.pow(2, Math.min(pollFails, 5)));
}

function armPoll(fn, baseMs) {
  const tick = async () => {
    const t0 = Date.now();
    if (!document.hidden) {
      try { await fn(); } catch (e) {}
    }
    const wait = Math.max(50, nextPollDelay(baseMs) - (Date.now() - t0));
    setTimeout(tick, wait);
  };
  tick();
}

async function post(path, body) {
  try {
    return await fetchWithTimeout(path, {
      method: "POST",
      headers: body ? {"Content-Type": "application/json"} : undefined,
      body: body ? JSON.stringify(body) : undefined
    });
  } catch (e) {
    return null;
  }
}

function stepSize() {
  const el = document.querySelector('input[name="step"]:checked');
  return el ? parseFloat(el.value) : 1;
}

async function step(axis, dir) {
  await post("/api/step", {axis, dir, step: stepSize()});
}

function fillCfg(s) {
  if (!s) return;
  if ($("cfgVmaxAz")) $("cfgVmaxAz").value = s.vmax_az;
  if ($("cfgVmaxEl")) $("cfgVmaxEl").value = s.vmax_el;
  if ($("cfgAccelAz")) $("cfgAccelAz").value = s.accel_az;
  if ($("cfgAccelEl")) $("cfgAccelEl").value = s.accel_el;
  if ($("cfgHomeAz")) $("cfgHomeAz").value = s.home_speed_az;
  if ($("cfgHomeEl")) $("cfgHomeEl").value = s.home_speed_el;
  if ($("cfgNorth")) $("cfgNorth").value = s.az_north_offset_deg;
  if ($("cfgUserAz")) $("cfgUserAz").value = (s.az ?? 0).toFixed(2);
  if ($("cfgParkAz")) $("cfgParkAz").value = s.park_az_deg;
  if ($("cfgParkEl")) $("cfgParkEl").value = s.park_el_deg;
  if ($("cfgAzSpd")) $("cfgAzSpd").value = s.az_steps_per_deg;
  if ($("cfgElSpd")) $("cfgElSpd").value = s.el_steps_per_deg;
  if ($("cfgSgAz")) $("cfgSgAz").value = s.sg_th_az;
  if ($("cfgSgEl")) $("cfgSgEl").value = s.sg_th_el;
  if ($("cfgIrunAz")) $("cfgIrunAz").value = s.irun_ma_az;
  if ($("cfgIrunEl")) $("cfgIrunEl").value = s.irun_ma_el;
  if ($("cfgIholdAz")) $("cfgIholdAz").value = s.ihold_ma_az;
  if ($("cfgIholdEl")) $("cfgIholdEl").value = s.ihold_ma_el;
  if ($("cfgDeadband")) $("cfgDeadband").value = s.deadband_deg;
  if ($("cfgToffAz")) $("cfgToffAz").value = s.toff_az;
  if ($("cfgToffEl")) $("cfgToffEl").value = s.toff_el;
  if ($("cfgTblAz")) $("cfgTblAz").value = String(s.tbl_az || 24);
  if ($("cfgTblEl")) $("cfgTblEl").value = String(s.tbl_el || 24);
  if ($("cfgHstrtAz")) $("cfgHstrtAz").value = s.hstrt_az;
  if ($("cfgHstrtEl")) $("cfgHstrtEl").value = s.hstrt_el;
  if ($("cfgHendAz")) $("cfgHendAz").value = s.hend_az;
  if ($("cfgHendEl")) $("cfgHendEl").value = s.hend_el;
  const chopAz = document.querySelector('input[name="cfgChopAz"][value="' + (s.use_spreadcycle_az ? "spreadcycle" : "stealthchop") + '"]');
  if (chopAz) chopAz.checked = true;
  const chopEl = document.querySelector('input[name="cfgChopEl"][value="' + (s.use_spreadcycle_el ? "spreadcycle" : "stealthchop") + '"]');
  if (chopEl) chopEl.checked = true;
  if ($("cfgHomeBoot")) $("cfgHomeBoot").checked = !!s.home_on_boot;
  if ($("cfgRezero00")) $("cfgRezero00").checked = !!s.rezero_on_00;
  if ($("cfgIdleDis")) $("cfgIdleDis").checked = !!s.idle_disable_drivers;
  if ($("cfgAzInv")) $("cfgAzInv").checked = !!s.az_dir_invert;
  if ($("cfgElInv")) $("cfgElInv").checked = !!s.el_dir_invert;
}

function showDriverState(id, ok, status, version, ifcnt) {
  const el = $(id);
  if (!el) return;
  const detail = "v0x" + Number(version || 0).toString(16).padStart(2, "0") + ", IFCNT " + (ifcnt ?? 0);
  el.textContent = (ok ? "OK" : (status || "failed")) + " (" + detail + ")";
  el.style.color = ok ? "var(--ok)" : "var(--danger)";
}

async function pollStatus() {
  if (statusBusy) return;
  statusBusy = true;
  try {
    const r = await fetchWithTimeout("/api/status");
    if (!r.ok) throw new Error("status " + r.status);
    const s = await r.json();
    lastStatus = s;
    pollFails = 0;
    $("connDot").className = "dot ok";
    $("connText").textContent = "Online";
    $("azVal").textContent = (s.az ?? 0).toFixed(2);
    $("elVal").textContent = (s.el ?? 0).toFixed(2);
    $("estopState").textContent = s.estop ? "ENGAGED" : "OFF";
    $("remoteLockState").textContent = s.remote_lock ? "LOCKED" : "OPEN";
    $("remoteLockState").style.color = s.remote_lock ? "var(--danger)" : "";
    if ($("driversEnState")) {
      if (s.drivers_en_hold_off) {
        $("driversEnState").textContent = "HOLD OFF (pulses OK)";
        $("driversEnState").style.color = "var(--danger)";
      } else {
        $("driversEnState").textContent = s.drivers_enabled ? "ON" : "OFF";
        $("driversEnState").style.color = s.drivers_enabled ? "var(--ok)" : "";
      }
    }
    setMotionDisabled(!!s.estop);
    $("limReed").className = "lim" + (s.reed ? " on" : "");
    $("limElMin").className = "lim" + (s.el_min ? " on" : "");
    $("homeInfo").textContent = s.homed ? "homed" : ("home:" + (s.home_phase || "?"));
    showDriverState("tmcAzState", s.tmc_az_ok, s.tmc_az_status, s.tmc_az_version, s.tmc_az_ifcnt);
    showDriverState("tmcElState", s.tmc_el_ok, s.tmc_el_status, s.tmc_el_version, s.tmc_el_ifcnt);
    const [x,y] = skyAzToXY(s.az||0, s.el||0);
    $("skyBeam").setAttribute("x2", x); $("skyBeam").setAttribute("y2", y);
    $("skyPos").setAttribute("cx", x); $("skyPos").setAttribute("cy", y);
    if (s.has_target) {
      const [tx,ty] = skyAzToXY(s.target_az||0, s.target_el||0);
      $("skyTgtBeam").setAttribute("x2", tx); $("skyTgtBeam").setAttribute("y2", ty);
      $("skyTgt").setAttribute("cx", tx); $("skyTgt").setAttribute("cy", ty);
      $("skyTgt").setAttribute("visibility", "visible");
      $("skyTgtBeam").setAttribute("visibility", "visible");
    } else {
      $("skyTgt").setAttribute("visibility", "hidden");
      $("skyTgtBeam").setAttribute("visibility", "hidden");
    }
    if (!calibLoaded) { fillCfg(s); calibLoaded = true; }
  } catch (e) {
    pollFails++;
    $("connDot").className = "dot bad";
    $("connText").textContent = "Offline";
  } finally {
    statusBusy = false;
  }
}

function logHasSelection() {
  const sel = window.getSelection();
  if (!sel || sel.isCollapsed || sel.rangeCount === 0) return false;
  const log = $("log");
  if (!log) return false;
  const node = sel.anchorNode;
  return !!(node && log.contains(node));
}

async function pollLog() {
  // Appending text rebuilds the node and clears selection — pause while selected.
  if (logBusy || logHasSelection() || pollFails > 2) return;
  logBusy = true;
  try {
    const r = await fetchWithTimeout("/api/log?since=" + logCursor);
    if (!r.ok) return;
    const t = await r.text();
    const next = r.headers.get("X-Log-Cursor");
    if (next) logCursor = parseInt(next, 10) || logCursor;
    if (t) {
      const log = $("log");
      log.textContent += t;
      log.scrollTop = log.scrollHeight;
    }
  } catch (e) {
  } finally {
    logBusy = false;
  }
}

let eventsText = "";
async function pollEvents() {
  if (eventsBusy || pollFails > 2) return;
  eventsBusy = true;
  try {
    const r = await fetchWithTimeout("/api/events");
    if (!r.ok) return;
    const t = await r.text();
    const count = r.headers.get("X-Event-Count") || "?";
    const boot = r.headers.get("X-Boot-Count") || "?";
    if ($("eventsMeta")) $("eventsMeta").textContent = count + " events · boot #" + boot;
    if (t !== eventsText) {
      eventsText = t;
      const el = $("events");
      const stick = el && (el.scrollTop + el.clientHeight >= el.scrollHeight - 24);
      el.textContent = t || "(no events yet)";
      if (stick) el.scrollTop = el.scrollHeight;
    }
  } catch (e) {
  } finally {
    eventsBusy = false;
  }
}

$("eventsClearBtn").onclick = async () => {
  if (!confirm("Clear persisted event history on the device?")) return;
  await post("/api/events/clear");
  eventsText = "";
  pollEvents();
};

$("skySvg").addEventListener("click", (ev) => {
  const rect = $("skySvg").getBoundingClientRect();
  const x = (ev.clientX - rect.left) * (220 / rect.width);
  const y = (ev.clientY - rect.top) * (220 / rect.height);
  const [az, el] = xyToAzEl(x, y);
  $("gotoAz").value = az.toFixed(2);
  $("gotoEl").value = el.toFixed(2);
});

$("gotoBtn").onclick = () => post("/api/goto", {az: parseFloat($("gotoAz").value||"0"), el: parseFloat($("gotoEl").value||"0")});
$("parkBtn").onclick = () => post("/api/park");
$("stopBtn").onclick = () => post("/api/stop");
$("upBtn").onclick = () => step("el", 1);
$("downBtn").onclick = () => step("el", -1);
$("leftBtn").onclick = () => step("az", -1);
$("rightBtn").onclick = () => step("az", 1);
$("estopBtn").onclick = () => post("/api/estop/on");
$("estopRelease").onclick = () => post("/api/estop/off");
if ($("driversOffBtn")) $("driversOffBtn").onclick = () => post("/api/drivers/off");
if ($("driversOnBtn")) $("driversOnBtn").onclick = () => post("/api/drivers/on");
$("remoteLockBtn").onclick = () => post("/api/remote/lock");
$("remoteUnlockBtn").onclick = () => {
  if (confirm("Allow Hamlib/rotctl clients to move the rotator again?")) {
    post("/api/remote/unlock");
  }
};
$("homeBtn").onclick = () => post("/api/home");
$("calAzBtn").onclick = () => post("/api/cal/az");
$("zeroAzBtn").onclick = () => {
  if (confirm("Home azimuth using the saved position and set the reed position to 0°?")) {
    post("/api/az/zero");
  }
};
$("zeroElBtn").onclick = () => {
  if (confirm("Move elevation down to its minimum endstop and set that position to 0°?")) {
    post("/api/el/zero");
  }
};
async function manualElCalRequest(path, body, successText) {
  const status = $("manualElCalStatus");
  try {
    const r = await post(path, body);
    const s = await r.json();
    if (!r.ok || !s.ok) {
      status.textContent = "Error: " + (s.error || r.status);
      return null;
    }
    status.textContent = successText;
    return s;
  } catch (e) {
    status.textContent = "Request failed";
    return null;
  }
}
$("manualElCalStart").onclick = () => {
  if (confirm("Home elevation to the 0° endstop and begin manual calibration?")) {
    manualElCalRequest("/api/cal/el/manual/start", null, "Homing to 0° — wait for home:done");
  }
};
$("manualElCalDown").onclick = () =>
  manualElCalRequest("/api/cal/el/manual/jog", {dir:-1, step:stepSize()}, "Jogged down");
$("manualElCalUp").onclick = () =>
  manualElCalRequest("/api/cal/el/manual/jog", {dir:1, step:stepSize()}, "Jogged up");
$("manualElCalCapture").onclick = async () => {
  if (!confirm("Use the current physical elevation as exactly 90° and save the calibration?")) return;
  const s = await manualElCalRequest("/api/cal/el/manual/capture90", null, "Calculating...");
  if (s) {
    $("manualElCalStatus").textContent =
      "Saved " + Number(s.steps_per_deg).toFixed(3) + " steps/deg (" + s.steps + " steps)";
    $("cfgElSpd").value = Number(s.steps_per_deg).toFixed(5);
  }
};
$("testAzMinus").onclick = () => post("/api/test/jog", {axis:"az", dir:-1});
$("testAzPlus").onclick = () => post("/api/test/jog", {axis:"az", dir:1});
$("testElMinus").onclick = () => post("/api/test/jog", {axis:"el", dir:-1});
$("testElPlus").onclick = () => post("/api/test/jog", {axis:"el", dir:1});
$("unwindAzMinus").onclick = () => {
  if (confirm("Rotate motor −360° to unwind coax (ignores ±270 limit)? Software az follows and is saved.")) {
    post("/api/az/unwind", {dir:-1});
  }
};
$("unwindAzPlus").onclick = () => {
  if (confirm("Rotate motor +360° to unwind coax (ignores ±270 limit)? Software az follows and is saved.")) {
    post("/api/az/unwind", {dir:1});
  }
};
$("wrapAzMinus").onclick = () => {
  if (confirm("Subtract 360° from the software azimuth only (no motor move)?")) {
    post("/api/az/wrap", {dir:-1});
  }
};
$("wrapAzPlus").onclick = () => {
  if (confirm("Add 360° to the software azimuth only (no motor move)?")) {
    post("/api/az/wrap", {dir:1});
  }
};
$("testDriversBtn").onclick = async () => {
  const r = await post("/api/drivers/test");
  if (!r) { alert("Request failed"); return; }
  const s = await r.json();
  if (!s.az || !s.el) {
    alert(s.error || "Driver test failed");
    return;
  }
  showDriverState("tmcAzState", s.az.ok, s.az.status, s.az.version, s.az.ifcnt);
  showDriverState("tmcElState", s.el.ok, s.el.status, s.el.version, s.el.ifcnt);
};

$("otaUploadBtn").onclick = () => {
  const file = $("otaFile").files[0];
  const password = $("otaPassword").value;
  if (!file) { alert("Select firmware.bin first"); return; }
  if (!password) { alert("Enter the OTA password"); return; }
  if (!confirm("Stop motion, install " + file.name + ", and reboot?")) return;

  const btn = $("otaUploadBtn");
  const status = $("otaStatus");
  btn.disabled = true;
  status.textContent = "Uploading 0%";

  const xhr = new XMLHttpRequest();
  xhr.open("POST", "/api/ota/web");
  xhr.setRequestHeader("Content-Type", "application/octet-stream");
  xhr.setRequestHeader("X-OTA-Password", password);
  xhr.upload.onprogress = (ev) => {
    if (ev.lengthComputable) status.textContent = "Uploading " + Math.round(ev.loaded * 100 / ev.total) + "%";
  };
  xhr.onload = () => {
    if (xhr.status >= 200 && xhr.status < 300) {
      status.textContent = "Installed. Rebooting…";
      setTimeout(() => location.reload(), 8000);
    } else {
      let message = "Update failed (" + xhr.status + ")";
      try { message = JSON.parse(xhr.responseText).error || message; } catch (e) {}
      status.textContent = message;
      btn.disabled = false;
    }
  };
  xhr.onerror = () => {
    status.textContent = "Connection lost during upload";
    btn.disabled = false;
  };
  xhr.send(file);
};

function setTab(name) {
  const settings = name === "settings";
  $("tabSettings").classList.toggle("active", settings);
  $("tabBookmarks").classList.toggle("active", !settings);
  $("panelSettings").classList.toggle("active", settings);
  $("panelBookmarks").classList.toggle("active", !settings);
  document.body.classList.toggle("cfg-open", settings);
  localStorage.setItem("uiTab", settings ? "settings" : "bookmarks");
}
$("tabSettings").onclick = () => setTab("settings");
$("tabBookmarks").onclick = () => { setTab("bookmarks"); loadBookmarks(); };
setTab(localStorage.getItem("uiTab") === "bookmarks" ? "bookmarks" : "settings");

function escHtml(s) {
  return String(s).replace(/[&<>"']/g, (c) => ({"&":"&amp;","<":"&lt;",">":"&gt;","\"":"&quot;","'":"&#39;"}[c]));
}
function renderBookmarks() {
  const n = bookmarks.length;
  if ($("bmCount")) $("bmCount").textContent = n + " / 25";
  if ($("bmNewBtn")) $("bmNewBtn").disabled = n >= 25;
  const empty = $("bmEmpty"), table = $("bmTable"), body = $("bmBody");
  if (!body) return;
  if (n === 0) {
    if (empty) empty.style.display = "block";
    if (table) table.style.display = "none";
    body.innerHTML = "";
    return;
  }
  if (empty) empty.style.display = "none";
  if (table) table.style.display = "table";
  body.innerHTML = bookmarks.map((b) =>
    "<tr>" +
      "<td>" + escHtml(b.name) + "</td>" +
      "<td>" + Number(b.az).toFixed(2) + "°</td>" +
      "<td>" + Number(b.el).toFixed(2) + "°</td>" +
      "<td class=\"bmActs\">" +
        "<button class=\"btn primary bmGo\" data-id=\"" + b.id + "\" type=\"button\">Go</button>" +
        "<button class=\"btn bmEdit\" data-id=\"" + b.id + "\" type=\"button\">Edit</button>" +
        "<button class=\"btn danger bmDel\" data-id=\"" + b.id + "\" type=\"button\">Delete</button>" +
      "</td>" +
    "</tr>"
  ).join("");
  body.querySelectorAll(".bmGo").forEach((btn) => {
    btn.onclick = () => {
      const b = bookmarks.find((x) => x.id === parseInt(btn.dataset.id, 10));
      if (b) post("/api/goto", {az: b.az, el: b.el});
    };
  });
  body.querySelectorAll(".bmEdit").forEach((btn) => {
    btn.onclick = () => openBookmarkDlg(parseInt(btn.dataset.id, 10));
  });
  body.querySelectorAll(".bmDel").forEach((btn) => {
    btn.onclick = async () => {
      const id = parseInt(btn.dataset.id, 10);
      const b = bookmarks.find((x) => x.id === id);
      if (!b || !confirm("Delete bookmark “" + b.name + "”?")) return;
      await post("/api/bookmarks/delete", {id});
      loadBookmarks();
    };
  });
  setMotionDisabled(!!lastStatus.estop);
}
async function loadBookmarks() {
  try {
    const r = await fetchWithTimeout("/api/bookmarks");
    if (!r.ok) return;
    const s = await r.json();
    bookmarks = s.bookmarks || [];
    renderBookmarks();
  } catch (e) {}
}
function fillBmFromCurrent() {
  $("bmAz").value = (lastStatus.az ?? 0).toFixed(2);
  $("bmEl").value = (lastStatus.el ?? 0).toFixed(2);
}
function openBookmarkDlg(id) {
  bookmarkEditId = (id == null ? null : id);
  const b = id == null ? null : bookmarks.find((x) => x.id === id);
  $("bmDlgTitle").textContent = b ? "Edit bookmark" : "New bookmark";
  $("bmName").value = b ? b.name : "";
  if (b) {
    $("bmAz").value = Number(b.az).toFixed(2);
    $("bmEl").value = Number(b.el).toFixed(2);
  } else {
    fillBmFromCurrent();
  }
  $("bmDlg").classList.add("open");
  setTimeout(() => $("bmName").focus(), 50);
}
function closeBookmarkDlg() { $("bmDlg").classList.remove("open"); }
$("bmNewBtn").onclick = () => {
  if (bookmarks.length >= 25) { alert("Maximum of 25 bookmarks"); return; }
  openBookmarkDlg(null);
};
$("bmUseCurBtn").onclick = fillBmFromCurrent;
$("bmDlgCancel").onclick = closeBookmarkDlg;
$("bmDlg").addEventListener("click", (ev) => { if (ev.target === $("bmDlg")) closeBookmarkDlg(); });
document.addEventListener("keydown", (ev) => {
  if (!$("bmDlg").classList.contains("open")) return;
  if (ev.key === "Escape") closeBookmarkDlg();
  if (ev.key === "Enter") $("bmDlgSave").click();
});
$("bmDlgSave").onclick = async () => {
  const name = ($("bmName").value || "").trim();
  const az = parseFloat($("bmAz").value);
  const el = parseFloat($("bmEl").value);
  if (!name) { alert("Enter a name"); return; }
  if (Number.isNaN(az) || Number.isNaN(el)) { alert("Enter valid az/el"); return; }
  const payload = {name, az, el};
  let r;
  if (bookmarkEditId == null) r = await post("/api/bookmarks", payload);
  else r = await post("/api/bookmarks/update", Object.assign({id: bookmarkEditId}, payload));
  if (!r || !r.ok) {
    let msg = "Save failed";
    try { msg = (await r.json()).error || msg; } catch (e) {}
    if (msg === "full") msg = "Maximum of 25 bookmarks";
    alert(msg);
    return;
  }
  closeBookmarkDlg();
  loadBookmarks();
};
loadBookmarks();

$("cfgLoadBtn").onclick = async () => {
  try {
    const r = await fetchWithTimeout("/api/config");
    if (r.ok) fillCfg(await r.json());
  } catch (e) {}
};
$("cfgSaveBtn").onclick = async () => {
  await post("/api/config", {
    vmax_az: parseFloat($("cfgVmaxAz").value),
    vmax_el: parseFloat($("cfgVmaxEl").value),
    accel_az: parseFloat($("cfgAccelAz").value),
    accel_el: parseFloat($("cfgAccelEl").value),
    home_speed_az: parseFloat($("cfgHomeAz").value),
    home_speed_el: parseFloat($("cfgHomeEl").value),
    az_north_offset_deg: parseFloat($("cfgNorth").value),
    park_az_deg: parseFloat($("cfgParkAz").value),
    park_el_deg: parseFloat($("cfgParkEl").value),
    az_steps_per_deg: parseFloat($("cfgAzSpd").value),
    el_steps_per_deg: parseFloat($("cfgElSpd").value),
    sg_th_az: parseInt($("cfgSgAz").value||"0",10),
    sg_th_el: parseInt($("cfgSgEl").value||"0",10),
    irun_ma_az: parseInt($("cfgIrunAz").value||"1200",10),
    irun_ma_el: parseInt($("cfgIrunEl").value||"1200",10),
    ihold_ma_az: parseInt($("cfgIholdAz").value||"600",10),
    ihold_ma_el: parseInt($("cfgIholdEl").value||"600",10),
    deadband_deg: parseFloat($("cfgDeadband").value||"0.5"),
    use_spreadcycle_az: (document.querySelector('input[name="cfgChopAz"]:checked')||{}).value !== "stealthchop",
    use_spreadcycle_el: (document.querySelector('input[name="cfgChopEl"]:checked')||{}).value !== "stealthchop",
    toff_az: parseInt($("cfgToffAz").value||"4",10),
    toff_el: parseInt($("cfgToffEl").value||"4",10),
    tbl_az: parseInt(($("cfgTblAz")||{}).value||"24",10),
    tbl_el: parseInt(($("cfgTblEl")||{}).value||"24",10),
    hstrt_az: parseInt($("cfgHstrtAz").value||"5",10),
    hstrt_el: parseInt($("cfgHstrtEl").value||"5",10),
    hend_az: parseInt($("cfgHendAz").value||"0",10),
    hend_el: parseInt($("cfgHendEl").value||"0",10),
    home_on_boot: $("cfgHomeBoot").checked,
    rezero_on_00: $("cfgRezero00").checked,
    idle_disable_drivers: $("cfgIdleDis").checked,
    az_dir_invert: $("cfgAzInv").checked,
    el_dir_invert: $("cfgElInv").checked
  });
};
$("cfgSetAzBtn").onclick = async () => {
  const wantAz = parseFloat($("cfgUserAz").value);
  if (Number.isNaN(wantAz)) { alert("Enter a valid azimuth"); return; }
  if (!confirm("Set software azimuth to " + wantAz.toFixed(2) + "° without moving the motor? (saved to NVS)")) return;
  await post("/api/config", { user_az_deg: wantAz });
};

document.addEventListener("visibilitychange", () => {
  if (!document.hidden) {
    pollFails = Math.min(pollFails, 1);
    pollStatus();
  }
});
armPoll(pollStatus, POLL_STATUS_MS);
armPoll(pollLog, POLL_LOG_MS);
armPoll(pollEvents, POLL_EVENTS_MS);
</script>
</body>
</html>
)HTML";
