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
  </style>
</head>
<body>
  <div class="wrap">
    <div class="card">
      <h1>PTS-3050DZ Rotator</h1>
      <div class="kpi">
        <div class="pill"><span id="connDot" class="dot bad"></span><span id="connText">Connecting…</span></div>
        <div class="pill"><span class="muted">E-Stop</span>&nbsp;<strong id="estopState">UNKNOWN</strong></div>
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
            <div class="muted">Elevation (deg)</div>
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
            <div class="muted">Elevation (0..90)</div>
            <input id="gotoEl" type="number" step="0.1" placeholder="0.0" />
          </div>
        </div>
        <div style="display:flex;gap:10px;margin-top:12px">
          <button id="gotoBtn" class="btn primary" style="flex:1">Go To</button>
          <button id="parkBtn" class="btn" style="flex:1">Park (0,0)</button>
        </div>
      </div>
    </div>

    <div class="card">
      <h2>Debug (Serial output)</h2>
      <pre id="log"></pre>
    </div>
  </div>

  <script>
    const $ = (id) => document.getElementById(id);
    const connDot = $("connDot"), connText = $("connText");
    const azVal = $("azVal"), elVal = $("elVal"), azBar=$("azBar"), elBar=$("elBar");
    const estopState = $("estopState");
    const estopBtn = $("estopBtn"), estopRelease = $("estopRelease");
    const stopBtn = $("stopBtn");
    const logEl = $("log");
    let logCursor = 0;
    let estop = false;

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
      if(!res.ok) throw new Error(await res.text());
      return res.text();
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
        elBar.style.width = (Math.max(0,Math.min(90,s.el))/90*100).toFixed(1)+"%";
        estop = !!s.estop;
        estopState.textContent = estop ? "ENGAGED" : "OFF";
        estopBtn.classList.toggle("off", !estop);
        setControlsEnabled(!estop);
      }catch(e){
        connDot.className = "dot bad";
        connText.textContent = "Offline";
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
          logEl.scrollTop = logEl.scrollHeight;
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

    estopBtn.onclick = ()=>api("/api/estop/on");
    estopRelease.onclick = ()=>api("/api/estop/off");

    setInterval(pollStatus, 300);
    setInterval(pollLog, 250);
    pollStatus(); pollLog();
  </script>
</body>
</html>
)HTML";

