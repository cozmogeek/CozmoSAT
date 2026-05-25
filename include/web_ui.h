#pragma once

// Minimal single-file UI served from flash.
// (Kept as plain string literals to avoid filesystem dependencies.)

static const char kFaviconSvg[] = R"SVG(
<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 128 128">
  <rect width="128" height="128" rx="18" fill="#0b1220"/>
  <g fill="none" stroke="#d7e3ff" stroke-width="6" stroke-linecap="round" stroke-linejoin="round">
    <path d="M28 70c24-20 48-20 72 0"/>
    <path d="M36 78c19-14 37-14 56 0"/>
    <path d="M44 86c14-9 26-9 40 0"/>
    <path d="M64 64l34-34"/>
    <path d="M86 30l12 4-4 12"/>
    <path d="M62 66l-18 36"/>
    <path d="M42 104h44"/>
  </g>
  <circle cx="98" cy="30" r="6" fill="#d7e3ff"/>
</svg>
)SVG";

static const char kIndexHtml[] = R"HTML(
<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8" />
  <meta name="viewport" content="width=device-width, initial-scale=1" />
  <title>Rotator Control</title>
  <link rel="icon" type="image/svg+xml" href="/favicon.svg" />
  <style>
    :root{
      --bg:#0b1220; --panel:#121a2c; --muted:#93a4c7; --fg:#e8f0ff;
      --accent:#4da3ff; --danger:#ff3b3b; --ok:#3ddc97;
      --border:rgba(255,255,255,.10);
    }
    *{box-sizing:border-box;font-family:system-ui,-apple-system,Segoe UI,Roboto,Arial,sans-serif}
    body{margin:0;background:var(--bg);color:var(--fg)}
    .wrap{max-width:1100px;margin:0 auto;padding:16px;display:flex;flex-direction:column;gap:12px}
    .row{display:grid;grid-template-columns:1fr 1fr;gap:12px}
    @media (max-width:900px){.row{grid-template-columns:1fr}}
    .card{background:var(--panel);border:1px solid var(--border);border-radius:14px;padding:14px}
    h1{font-size:18px;margin:0 0 8px 0}
    h2{font-size:14px;margin:0 0 10px 0;color:var(--muted);font-weight:600}
    .kpi{display:flex;gap:14px;align-items:center;justify-content:space-between}
    .kpi .val{font-size:28px;font-weight:700}
    .muted{color:var(--muted);font-size:12px}
    .grid2{display:grid;grid-template-columns:1fr 1fr;gap:10px}
    .btn{appearance:none;border:1px solid var(--border);background:#0f1730;color:var(--fg);
         padding:10px 12px;border-radius:12px;cursor:pointer;font-weight:650}
    .btn:hover{border-color:rgba(255,255,255,.22)}
    .btn:disabled{opacity:.45;cursor:not-allowed}
    .btn.primary{border-color:rgba(77,163,255,.55);background:rgba(77,163,255,.15)}
    .btn.danger{border-color:rgba(255,59,59,.55);background:rgba(255,59,59,.15)}
    .btn.icon{padding:8px 10px;min-width:40px;display:inline-flex;align-items:center;justify-content:center}
    .btn.icon .icon{font-size:16px;line-height:1}
    .pill{display:inline-flex;align-items:center;gap:8px;padding:6px 10px;border-radius:999px;
          border:1px solid var(--border);background:#0f1730;font-size:12px}
    .dot{width:9px;height:9px;border-radius:50%}
    .dot.ok{background:var(--ok)}
    .dot.bad{background:var(--danger)}
    .controls{display:grid;grid-template-columns:120px 120px 120px;justify-content:center;gap:10px}
    .controls .spacer{visibility:hidden}
    .steps{display:flex;gap:8px;flex-wrap:wrap}
    .steps input{accent-color:var(--accent)}
    input[type="number"]{width:100%;padding:10px 10px;border-radius:12px;border:1px solid var(--border);
      background:#0f1730;color:var(--fg);font-weight:650}
    .estop{
      width:120px;height:120px;border-radius:50%;
      border:2px solid rgba(255,59,59,.55);
      background:radial-gradient(circle at 30% 30%, #ff6a6a, #c40000 55%, #5a0000);
      box-shadow:0 10px 30px rgba(255,0,0,.12), inset 0 0 18px rgba(255,255,255,.25);
      color:#fff;font-size:16px;font-weight:900;letter-spacing:.5px;text-transform:uppercase;
    }
    .estop.off{filter:saturate(.65) brightness(.85);opacity:.85}
    pre{margin:0;max-height:240px;overflow:auto;background:#070c16;border:1px solid var(--border);
        border-radius:12px;padding:10px;font-size:12px;line-height:1.35}
    .bar{height:8px;border-radius:999px;background:#0f1730;border:1px solid var(--border);overflow:hidden}
    .bar>div{height:100%;background:linear-gradient(90deg,var(--accent),#7ad1ff)}
    .log-toolbar{display:flex;align-items:center;justify-content:space-between;gap:10px;flex-wrap:wrap;margin-bottom:10px}
    .log-toolbar h2{margin:0}
    .collapsed{display:none !important}
  </style>
</head>
<body>
  <div class="wrap">
    <div class="card">
      <h1>PTS-3050DZ Rotator</h1>
      <div class="kpi">
        <div class="pill"><span id="connDot" class="dot bad"></span><span id="connText">Connecting…</span></div>
        <div class="pill"><span class="muted">E-Stop</span>&nbsp;<strong id="estopState">UNKNOWN</strong></div>
        <button id="cfgToggleBtn" type="button" class="btn icon" title="Config" aria-controls="cfgPanel" aria-expanded="false"><span class="icon">⚙</span></button>
      </div>
    </div>

    <div class="row">
      <div class="card">
        <h2>Indicators</h2>
        <div class="grid2">
          <div>
            <div class="muted">Azimuth (deg)</div>
            <div class="val" id="azVal">--</div>
            <div class="bar"><div id="azBar" style="width:0%"></div></div>
          </div>
          <div>
            <div class="muted">Elevation (deg) <span id="elRangeText"></span></div>
            <div class="val" id="elVal">--</div>
            <div class="bar"><div id="elBar" style="width:0%"></div></div>
          </div>
        </div>
      </div>

      <div class="card">
        <h2>Emergency stop</h2>
        <div style="display:flex;gap:14px;align-items:center;justify-content:space-between;flex-wrap:wrap">
          <button id="estopBtn" class="estop off">STOP</button>
          <div style="flex:1;min-width:220px">
            <div class="muted" style="margin-bottom:6px">When engaged, motion commands are blocked and rotctl port rejects commands until released.</div>
            <button id="estopRelease" class="btn" style="width:100%">Release E-Stop</button>
          </div>
        </div>
      </div>
    </div>

    <div class="row">
      <div class="card">
        <h2>Manual step controls</h2>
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

      <div class="card">
        <h2>Go To / Park</h2>
        <div class="grid2">
          <div>
            <div class="muted">Azimuth (0..360)</div>
            <input id="gotoAz" type="number" step="0.1" placeholder="0.0" />
          </div>
          <div>
            <div class="muted">Elevation — absolute user ° (Hamlib rotctl uses 0…90° mapped to your el_min…el_max)</div>
            <input id="gotoEl" type="number" step="0.1" placeholder="0.0" />
          </div>
        </div>
        <div style="display:flex;gap:10px;margin-top:12px">
          <button id="gotoBtn" class="btn primary" style="flex:1">Go To</button>
          <button id="parkBtn" class="btn" style="flex:1">Park (0,0)</button>
        </div>
      </div>
    </div>

    <div class="row collapsed" id="cfgPanel">
      <div class="card" style="grid-column:1/-1">
        <div style="display:flex;align-items:center;justify-content:space-between;gap:10px;flex-wrap:wrap;margin-bottom:10px">
          <h2 style="margin:0">Config / Calibration</h2>
          <div class="muted">Saved in flash (NVS)</div>
        </div>
        <div class="grid2">
          <div>
            <div class="muted" title="Elevation sign: +1 or -1. Use -1 if elevation increases in the opposite physical direction.">Scale (1 or −1)</div>
            <input id="cfgScale" type="number" step="1" placeholder="1" />
          </div>
          <div>
            <div class="muted" title="Elevation offset in user degrees. Used in el_user = scale * el_device + offset.">Offset (deg)</div>
            <input id="cfgOff" type="number" step="0.1" placeholder="0" />
          </div>
          <div>
            <div class="muted" title="Minimum allowed user elevation (deg). Clamps GoTo/Step/Park targets.">Min el (deg)</div>
            <input id="cfgMin" type="number" step="0.1" placeholder="-20" />
          </div>
          <div>
            <div class="muted" title="Maximum allowed user elevation (deg). Clamps GoTo/Step/Park targets.">Max el (deg)</div>
            <input id="cfgMax" type="number" step="0.1" placeholder="70" />
          </div>
          <div>
            <div class="muted" title="Swap Pelco tilt up/down bits if motion direction is reversed vs position feedback.">Invert Pelco tilt wires (0/1)</div>
            <input id="cfgTiltInv" type="number" step="1" min="0" max="1" placeholder="0" />
          </div>
          <div>
            <div class="muted" title="Park azimuth target in user degrees. Used by Park button and Hamlib K/\\park.">Park az (user deg)</div>
            <input id="cfgParkAz" type="number" step="0.1" placeholder="0" />
          </div>
          <div>
            <div class="muted" title="Park elevation target in user degrees. Used by Park button and Hamlib K/\\park.">Park el (user deg)</div>
            <input id="cfgParkEl" type="number" step="0.1" placeholder="0" />
          </div>
          <div>
            <div class="muted" title="Enable if your head cannot wrap through 0/360 (hard endstops). If enabled, tracking stays within az_min..az_max and avoids crossing the dead zone.">Az end-stops enabled (0/1)</div>
            <input id="cfgAzEnd" type="number" step="1" min="0" max="1" placeholder="1" />
          </div>
          <div>
            <div class="muted" title="Minimum allowed azimuth in user degrees when endstops are enabled.">Az min (deg)</div>
            <input id="cfgAzMin" type="number" step="0.1" placeholder="5" />
          </div>
          <div>
            <div class="muted" title="Maximum allowed azimuth in user degrees when endstops are enabled.">Az max (deg)</div>
            <input id="cfgAzMax" type="number" step="0.1" placeholder="355" />
          </div>
          <div>
            <div class="muted" title="Azimuth offset applied to everything (UI/status/rotctl targets and replies). user_az = raw_az + az_offset. Use this to place the dead zone wherever you want.">Az offset (deg)</div>
            <input id="cfgAzOff" type="number" step="0.1" placeholder="0" />
          </div>
          <div>
            <div class="muted" title="Safety margin (deg) used by Set Right/Left Stop buttons so limits are not exactly at the mechanical stop.">Az margin (deg)</div>
            <input id="cfgAzMargin" type="number" step="0.1" placeholder="5" />
          </div>
          <div>
            <div class="muted" title="Maximum Pelco pan speed used during GoTo/Step/Park tracking (1..63).">Track max pan speed (1..63)</div>
            <input id="cfgTrkMaxPan" type="number" step="1" min="1" max="63" placeholder="55" />
          </div>
          <div>
            <div class="muted" title="Maximum Pelco tilt speed used during GoTo/Step/Park tracking (1..63).">Track max tilt speed (1..63)</div>
            <input id="cfgTrkMaxTilt" type="number" step="1" min="1" max="63" placeholder="55" />
          </div>
          <div>
            <div class="muted" title="Tracking gain for pan: speed ≈ |az_err| * Kp (capped by max, floored by min).">Track Kp pan</div>
            <input id="cfgTrkKpPan" type="number" step="0.1" placeholder="4.0" />
          </div>
          <div>
            <div class="muted" title="Tracking gain for tilt: speed ≈ |el_err| * Kp (capped by max, floored by min).">Track Kp tilt</div>
            <input id="cfgTrkKpTilt" type="number" step="0.1" placeholder="4.0" />
          </div>
          <div>
            <div class="muted" title="Minimum Pelco pan speed while tracking. Raise if it stalls a few degrees away.">Track min pan speed (1..63)</div>
            <input id="cfgTrkMinPan" type="number" step="1" min="1" max="63" placeholder="6" />
          </div>
          <div>
            <div class="muted" title="Minimum Pelco tilt speed while tracking. Raise if it stalls a few degrees away.">Track min tilt speed (1..63)</div>
            <input id="cfgTrkMinTilt" type="number" step="1" min="1" max="63" placeholder="6" />
          </div>
          <div>
            <div class="muted" title="Failsafe: if position isn’t changing while the target is still far away, stop after this many milliseconds. Increase if your head is slow to respond.">Failsafe no-progress (ms)</div>
            <input id="cfgFsNoProg" type="number" step="100" min="500" max="30000" placeholder="4000" />
          </div>
        </div>
        <div style="display:flex;gap:10px;margin-top:12px;flex-wrap:wrap">
          <button id="cfgLoadBtn" class="btn" style="flex:1">Load from device</button>
          <button id="cfgSaveBtn" class="btn primary" style="flex:1">Save to flash</button>
        </div>
        <div style="display:flex;gap:10px;margin-top:10px;flex-wrap:wrap">
          <button id="azSetRightBtn" class="btn" style="flex:1" title="Jog to the RIGHT mechanical stop, then click to set az_offset and az_min based on the current position.">Set Right Stop</button>
          <button id="azSetLeftBtn" class="btn" style="flex:1" title="Jog to the LEFT mechanical stop, then click to set az_max based on the current position.">Set Left Stop</button>
          <button id="azZeroBtn" class="btn" style="flex:1" title="Make the current azimuth read 0°, save az_offset/az_min/az_max to flash (NVS), and update the fields below.">Set Azimuth Zero</button>
        </div>
        <div class="muted" style="margin-top:8px">POST /api/config: el_scale, el_offset_deg, el_min_deg, el_max_deg, tilt_cmd_invert (bool), park_az_deg, park_el_deg, az_endstops (bool), az_min_deg, az_max_deg, az_offset_deg, track_max_pan, track_max_tilt, track_kp_pan, track_kp_tilt, track_min_pan, track_min_tilt, failsafe_no_progress_ms.</div>
      </div>
    </div>

    <div class="card">
      <div class="log-toolbar">
        <h2>Debug (Serial output)</h2>
        <button type="button" id="logPauseBtn" class="btn">Pause log</button>
      </div>
      <pre id="log"></pre>
    </div>
  </div>

  <script>
    const $ = (id) => document.getElementById(id);
    const connDot = $("connDot"), connText = $("connText");
    const azVal = $("azVal"), elVal = $("elVal"), azBar=$("azBar"), elBar=$("elBar");
    const elRangeText = $("elRangeText");
    const estopState = $("estopState");
    const estopBtn = $("estopBtn"), estopRelease = $("estopRelease");
    const stopBtn = $("stopBtn");
    const cfgToggleBtn = $("cfgToggleBtn");
    const cfgPanel = $("cfgPanel");
    const logEl = $("log"), logPauseBtn = $("logPauseBtn");
    let logCursor = 0;
    let logPaused = false;
    let estop = false;
    let calibFormSeeded = false;
    let cfgSaveInFlight = false;
    let azStopInFlight = false;

    function setCfgPanelOpen(open){
      if(!cfgPanel || !cfgToggleBtn) return;
      cfgPanel.classList.toggle("collapsed", !open);
      cfgToggleBtn.setAttribute("aria-expanded", open ? "true" : "false");
      try{ localStorage.setItem("cfgPanelOpen", open ? "1" : "0"); }catch(e){}
    }
    function getCfgPanelOpenDefault(){
      try{
        const v = localStorage.getItem("cfgPanelOpen");
        if(v === "1") return true;
        if(v === "0") return false;
      }catch(e){}
      return false; // default collapsed
    }
    if(cfgToggleBtn && cfgPanel){
      setCfgPanelOpen(getCfgPanelOpenDefault());
      cfgToggleBtn.onclick = ()=>setCfgPanelOpen(cfgPanel.classList.contains("collapsed"));
    }

    function syncLogPauseBtn(){
      logPauseBtn.textContent = logPaused ? "Resume log" : "Pause log";
      logPauseBtn.setAttribute("aria-pressed", logPaused ? "true" : "false");
      logPauseBtn.classList.toggle("primary", logPaused);
    }
    logPauseBtn.onclick = ()=>{
      logPaused = !logPaused;
      syncLogPauseBtn();
      if(!logPaused) logEl.scrollTop = logEl.scrollHeight;
    };
    syncLogPauseBtn();

    function stepValue(){
      const r = document.querySelector('input[name="step"]:checked');
      return r ? parseFloat(r.value) : 1;
    }
    function setControlsEnabled(enabled){
      ["upBtn","downBtn","leftBtn","rightBtn","gotoBtn","parkBtn","stopBtn"].forEach(id=>{
        const b=$(id); if(b) b.disabled = !enabled;
      });
    }

    async function api(path, body){
      const res = await fetch(path, {method:"POST", headers: {"Content-Type":"application/json"}, body: body?JSON.stringify(body):""});
      const ct = (res.headers.get("Content-Type") || "").toLowerCase();
      const text = await res.text();
      if(!res.ok) throw new Error(text);
      if(ct.includes("application/json") || (text.length && text.trimStart().startsWith("{"))){
        try{ return JSON.parse(text); }catch(e){ return {ok:true}; }
      }
      return text;
    }

    // Populate config inputs from /api/config or calibration POST replies.
    function loadCalibFromConfig(c){
      if(!c || typeof c !== "object") return;
      const setNum = (id, v) => { if ($(id) && v != null && !Number.isNaN(v)) $(id).value = String(v); };
      if (c.el_scale != null) setNum("cfgScale", c.el_scale);
      if (c.el_offset_deg != null) setNum("cfgOff", c.el_offset_deg);
      if (c.el_min_deg != null) setNum("cfgMin", c.el_min_deg);
      if (c.el_max_deg != null) setNum("cfgMax", c.el_max_deg);
      if (c.tilt_cmd_invert != null && $("cfgTiltInv")) $("cfgTiltInv").value = c.tilt_cmd_invert ? "1" : "0";
      if (c.park_az_deg != null) setNum("cfgParkAz", c.park_az_deg);
      if (c.park_el_deg != null) setNum("cfgParkEl", c.park_el_deg);
      if (c.az_endstops != null && $("cfgAzEnd")) $("cfgAzEnd").value = c.az_endstops ? "1" : "0";
      if (c.az_min_deg != null) setNum("cfgAzMin", c.az_min_deg);
      if (c.az_max_deg != null) setNum("cfgAzMax", c.az_max_deg);
      if (c.az_offset_deg != null) setNum("cfgAzOff", c.az_offset_deg);
      if (c.track_max_pan != null) setNum("cfgTrkMaxPan", c.track_max_pan);
      if (c.track_max_tilt != null) setNum("cfgTrkMaxTilt", c.track_max_tilt);
      if (c.track_kp_pan != null) setNum("cfgTrkKpPan", c.track_kp_pan);
      if (c.track_kp_tilt != null) setNum("cfgTrkKpTilt", c.track_kp_tilt);
      if (c.track_min_pan != null) setNum("cfgTrkMinPan", c.track_min_pan);
      if (c.track_min_tilt != null) setNum("cfgTrkMinTilt", c.track_min_tilt);
      if (c.failsafe_no_progress_ms != null) setNum("cfgFsNoProg", c.failsafe_no_progress_ms);
    }

    async function refreshCalibInputsFromDevice(){
      const res = await fetch("/api/config");
      if(!res.ok) return;
      const c = await res.json();
      if(c && c.ok !== false) loadCalibFromConfig(c);
    }

    async function pollStatus(){
      try{
        const res = await fetch("/api/status");
        if(!res.ok) throw new Error(await res.text());
        const s = await res.json();
        connDot.className = "dot ok";
        connText.textContent = "Online";
        azVal.textContent = s.az.toFixed(2);
        elVal.textContent = s.el.toFixed(2);
        azBar.style.width = ((s.az % 360)/360*100).toFixed(1)+"%";
        const elMin = typeof s.el_min === "number" ? s.el_min : -20;
        const elMax = typeof s.el_max === "number" ? s.el_max : 70;
        const elSpan = elMax - elMin;
        const elPct = elSpan > 1e-6 ? ((s.el - elMin) / elSpan * 100) : 0;
        elBar.style.width = Math.max(0, Math.min(100, elPct)).toFixed(1)+"%";
        if (elRangeText) elRangeText.textContent = "(range "+elMin.toFixed(0)+"°…"+elMax.toFixed(0)+"°)";
        estop = !!s.estop;
        estopState.textContent = estop ? "ENGAGED" : "OFF";
        estopBtn.classList.toggle("off", !estop);
        setControlsEnabled(!estop);
        if (!calibFormSeeded) {
          loadCalibFromStatus(s);
          calibFormSeeded = true;
        }
      }catch(e){
        connDot.className = "dot bad";
        connText.textContent = "Offline";
        calibFormSeeded = false;
      }
    }

    async function pollLog(){
      try{
        const res = await fetch("/api/log?since="+logCursor);
        if(!res.ok) return;
        const next = res.headers.get("X-Log-Cursor");
        const text = await res.text();
        if(next) logCursor = parseInt(next,10) || logCursor;
        if(text){
          logEl.textContent += text;
          if(!logPaused) logEl.scrollTop = logEl.scrollHeight;
        }
      }catch(e){}
    }

    async function doStep(axis, dir){
      const step = stepValue();
      await api("/api/step", {axis, dir, step});
    }

    $("upBtn").onclick = ()=>doStep("el", +1);
    $("downBtn").onclick = ()=>doStep("el", -1);
    $("leftBtn").onclick = ()=>doStep("az", -1);
    $("rightBtn").onclick = ()=>doStep("az", +1);
    stopBtn.onclick = ()=>api("/api/stop");

    $("gotoBtn").onclick = async ()=>{
      const az = parseFloat($("gotoAz").value || "0");
      const el = parseFloat($("gotoEl").value || "0");
      await api("/api/goto", {az, el});
    };
    $("parkBtn").onclick = ()=>api("/api/park");

    function loadCalibFromStatus(s){
      $("cfgScale").value = String(s.el_scale != null ? s.el_scale : 1);
      $("cfgOff").value = String(s.el_offset != null ? s.el_offset : 0);
      $("cfgMin").value = String(s.el_min != null ? s.el_min : -20);
      $("cfgMax").value = String(s.el_max != null ? s.el_max : 70);
      if ($("cfgTiltInv")) $("cfgTiltInv").value = s.tilt_cmd_invert ? "1" : "0";
      if ($("cfgParkAz") && s.park_az_deg != null) $("cfgParkAz").value = String(s.park_az_deg);
      if ($("cfgParkEl") && s.park_el_deg != null) $("cfgParkEl").value = String(s.park_el_deg);
      if ($("cfgAzEnd") && s.az_endstops != null) $("cfgAzEnd").value = s.az_endstops ? "1" : "0";
      if ($("cfgAzMin") && s.az_min != null) $("cfgAzMin").value = String(s.az_min);
      if ($("cfgAzMax") && s.az_max != null) $("cfgAzMax").value = String(s.az_max);
      if ($("cfgAzOff") && s.az_offset_deg != null) $("cfgAzOff").value = String(s.az_offset_deg);
      if ($("cfgTrkMaxPan") && s.track_max_pan != null) $("cfgTrkMaxPan").value = String(s.track_max_pan);
      if ($("cfgTrkMaxTilt") && s.track_max_tilt != null) $("cfgTrkMaxTilt").value = String(s.track_max_tilt);
      if ($("cfgTrkKpPan") && s.track_kp_pan != null) $("cfgTrkKpPan").value = String(s.track_kp_pan);
      if ($("cfgTrkKpTilt") && s.track_kp_tilt != null) $("cfgTrkKpTilt").value = String(s.track_kp_tilt);
      if ($("cfgTrkMinPan") && s.track_min_pan != null) $("cfgTrkMinPan").value = String(s.track_min_pan);
      if ($("cfgTrkMinTilt") && s.track_min_tilt != null) $("cfgTrkMinTilt").value = String(s.track_min_tilt);
      if ($("cfgFsNoProg") && s.failsafe_no_progress_ms != null) $("cfgFsNoProg").value = String(s.failsafe_no_progress_ms);
    }
    $("cfgLoadBtn").onclick = async ()=>{
      await refreshCalibInputsFromDevice();
      calibFormSeeded = true;
    };
    $("cfgSaveBtn").onclick = async ()=>{
      if (cfgSaveInFlight) return;
      cfgSaveInFlight = true;
      const btn = $("cfgSaveBtn");
      const prevText = btn ? btn.textContent : "";
      if (btn) { btn.disabled = true; btn.textContent = "Saving…"; }
      const body = {
        el_scale: parseFloat($("cfgScale").value || "1"),
        el_offset_deg: parseFloat($("cfgOff").value || "0"),
        el_min_deg: parseFloat($("cfgMin").value || "-20"),
        el_max_deg: parseFloat($("cfgMax").value || "70"),
        tilt_cmd_invert: parseInt($("cfgTiltInv").value || "0", 10) !== 0,
        park_az_deg: parseFloat($("cfgParkAz").value || "0"),
        park_el_deg: parseFloat($("cfgParkEl").value || "0"),
        az_endstops: parseInt($("cfgAzEnd").value || "1", 10) !== 0,
        az_min_deg: parseFloat($("cfgAzMin").value || "5"),
        az_max_deg: parseFloat($("cfgAzMax").value || "355"),
        az_offset_deg: parseFloat($("cfgAzOff").value || "0"),
        track_max_pan: parseInt($("cfgTrkMaxPan").value || "55", 10),
        track_max_tilt: parseInt($("cfgTrkMaxTilt").value || "55", 10),
        track_kp_pan: parseFloat($("cfgTrkKpPan").value || "4.0"),
        track_kp_tilt: parseFloat($("cfgTrkKpTilt").value || "4.0"),
        track_min_pan: parseInt($("cfgTrkMinPan").value || "6", 10),
        track_min_tilt: parseInt($("cfgTrkMinTilt").value || "6", 10),
        failsafe_no_progress_ms: parseInt($("cfgFsNoProg").value || "4000", 10),
      };
      try{
        await api("/api/config", body);
      } finally {
        cfgSaveInFlight = false;
        if (btn) { btn.disabled = false; btn.textContent = prevText || "Save to flash"; }
      }
    };

    const azSetRightBtn = $("azSetRightBtn");
    const azSetLeftBtn = $("azSetLeftBtn");
    const azZeroBtn = $("azZeroBtn");
    if (azSetRightBtn) azSetRightBtn.onclick = async ()=>{
      if (azStopInFlight) return;
      azStopInFlight = true;
      const prev = azSetRightBtn.textContent;
      azSetRightBtn.disabled = true;
      azSetRightBtn.textContent = "Setting…";
      const display_az = parseFloat($("gotoAz").value || "0"); // desired az reading at the right stop
      const margin_deg = parseFloat($("cfgAzMargin").value || "5");
      try{
        const r = await api("/api/az/stop/right", {display_az, margin_deg});
        loadCalibFromConfig(r);
        await refreshCalibInputsFromDevice();
        calibFormSeeded = true;
        await pollStatus();
      } finally {
        azStopInFlight = false;
        azSetRightBtn.disabled = false;
        azSetRightBtn.textContent = prev;
      }
    };
    if (azSetLeftBtn) azSetLeftBtn.onclick = async ()=>{
      if (azStopInFlight) return;
      azStopInFlight = true;
      const prev = azSetLeftBtn.textContent;
      azSetLeftBtn.disabled = true;
      azSetLeftBtn.textContent = "Setting…";
      const margin_deg = parseFloat($("cfgAzMargin").value || "5");
      try{
        const r = await api("/api/az/stop/left", {margin_deg});
        loadCalibFromConfig(r);
        await refreshCalibInputsFromDevice();
        calibFormSeeded = true;
        await pollStatus();
      } finally {
        azStopInFlight = false;
        azSetLeftBtn.disabled = false;
        azSetLeftBtn.textContent = prev;
      }
    };

    if (azZeroBtn) azZeroBtn.onclick = async ()=>{
      if (azStopInFlight) return;
      azStopInFlight = true;
      const prev = azZeroBtn.textContent;
      azZeroBtn.disabled = true;
      azZeroBtn.textContent = "Setting…";
      const margin_deg = parseFloat($("cfgAzMargin").value || "0");
      try{
        const r = await api("/api/az/zero", {margin_deg});
        if (r && r.ok === false) throw new Error(r.error || "az_zero_failed");
        loadCalibFromConfig(r);
        await refreshCalibInputsFromDevice();
        calibFormSeeded = true;
        await pollStatus();
        azZeroBtn.textContent = "Saved";
      } finally {
        azStopInFlight = false;
        azZeroBtn.disabled = false;
        if (azZeroBtn.textContent === "Saved") {
          setTimeout(()=>{ if (azZeroBtn.textContent === "Saved") azZeroBtn.textContent = prev; }, 1500);
        } else {
          azZeroBtn.textContent = prev;
        }
      }
    };

    estopBtn.onclick = ()=>api("/api/estop/on");
    estopRelease.onclick = ()=>api("/api/estop/off");

    setInterval(pollStatus, 300);
    setInterval(pollLog, 250);
    pollStatus(); pollLog();
  </script>
</body>
</html>
)HTML";

