// ZGW dashboard client: Server-Sent Events in, small JSON POSTs out. No dependencies.
"use strict";

const $ = (id) => document.getElementById(id);
const SEVERITY = { E2E: "critical", RATE: "critical", FIREWALL: "critical", FLOOD: "serious",
                   UNKNOWN_ID: "warning", TIMEOUT: "warning", HMI: "critical",
                   PLAUSIBILITY: "critical" };
const css = getComputedStyle(document.documentElement);
const COLOR = { safety: css.getPropertyValue("--safety").trim(), comfort: css.getPropertyValue("--comfort").trim(),
                text2: css.getPropertyValue("--text-2").trim(), border: css.getPropertyValue("--border").trim() };

let view = null;
let lastAlertSeq = 0;

// ---- formatting ------------------------------------------------------------
function us(v) {
  if (v == null) return "–";
  if (v >= 1e6) return (v / 1e6).toFixed(2) + " s";
  if (v >= 1e3) return (v / 1e3).toFixed(v >= 1e4 ? 0 : 1) + " ms";
  return Math.round(v) + " µs";
}
const hex = (id) => "0x" + id.toString(16).toUpperCase().padStart(3, "0");
const sig = (msg, name, digits = 0) => {
  const m = view.signals[msg];
  return m && m[name] != null ? m[name].toFixed(digits) : "–";
};

// ---- server I/O ---------------------------------------------------------------
async function post(path, body) {
  try {
    const r = await fetch(path, { method: "POST", headers: { "Content-Type": "application/json" },
                                   body: JSON.stringify(body) });
    return r.json();
  } catch (e) { console.error(e); }
}

function connect() {
  const es = new EventSource("/events");
  es.onmessage = (ev) => { view = JSON.parse(ev.data); render(); };
  es.onerror = () => { $("conn").className = "pill bad"; $("conn").textContent = "● dashboard offline"; };
}

// ---- rendering --------------------------------------------------------------------
function render() {
  const s = view.snap || {};
  const gw = s.gw;
  $("conn").className = "pill " + (view.connected ? "ok" : "bad");
  $("conn").textContent = view.connected ? "● QNX live" : "● no telemetry";
  if (gw) {
    $("mode").className = "pill " + (gw.naive ? "warn" : "ok");
    $("mode").textContent = gw.naive ? "NAIVE gateway" : "PRIORITISED gateway";
    $("uptime").textContent = `gateway up ${gw.uptime.toFixed(0)} s`;
  }
  renderVehicle();
  renderLatency(gw);
  renderIds(s);
  renderComfort();
  renderSystem(s);
  drawChart();
}

function renderVehicle() {
  $("v-speed").textContent = sig("ECM_Vehicle", "VehicleSpeed");
  $("v-rpm").textContent = sig("ECM_Vehicle", "EngineRPM");
  const gear = sig("ECM_Vehicle", "Gear");
  $("v-gear").textContent = gear === "0" ? "N" : gear;
  $("v-steer").textContent = sig("EPS_Steering", "SteeringAngle") + "°";
  $("v-thr").textContent = sig("ECM_Vehicle", "Throttle") + "%";
  const brake = view.signals.ESC_Brake ? view.signals.ESC_Brake.BrakePressure : 0;
  $("v-brake").style.width = Math.min(100, brake / 1.5) + "%";
  $("v-brake-val").textContent = brake.toFixed(0) + " bar";
  $("f-abs").classList.toggle("on", !!(view.signals.ESC_Brake && view.signals.ESC_Brake.AbsActive));
  $("f-rear").classList.toggle("on", !!view.rear["ESC_Brake.BrakePedal"]);
}

function tile(el, name, d) {
  el.className = "tile " + name;
  if (!d) { el.innerHTML = `<div class="head">${name}</div><div class="big">–</div>`; return; }
  const miss = d.miss > 0 ? `<span class="miss">${d.miss} missed</span>` : `<span>0 missed</span>`;
  el.innerHTML = `
    <div class="head"><span>${name} path</span><span>${d.prio ? "FIFO " + d.prio : "default prio"}</span></div>
    <div class="big">${us(d.avg_us)} <small class="muted">avg</small></div>
    <div class="row"><span>p99 <b>&lt;${us(d.p99_us)}</b></span><span>max <b>${us(d.max_us)}</b></span>
      <span>deadline <b>${us(d.deadline_us)}</b></span>${miss}<span><b>${d.fwd}</b> fwd</span></div>`;
}

function renderLatency(gw) {
  tile($("t-safety"), "safety", gw && gw.safety);
  tile($("t-comfort"), "comfort", gw && gw.comfort);
}

function renderIds(s) {
  const ids = s.ids;
  $("ids-state").textContent = ids ? (ids.learning ? "learning baseline…" :
    `${ids.inspected} frames inspected · chassis ${ids.load[0]} fps · comfort ${ids.load[1]} fps`) : "not running";
  if (ids) {
    $("ids-counts").innerHTML = Object.entries(ids.by_type).map(([k, v]) =>
      `<div class="count">${k.replace("_", " ")}<b>${v}</b></div>`).join("");
  }
  if (!view.alerts.length) return;
  const newest = view.alerts[0].seq;
  $("alerts").innerHTML = view.alerts.slice(0, 40).map((a) => `
    <li class="${a.seq > lastAlertSeq && lastAlertSeq ? "new" : ""}">
      <span class="badge ${SEVERITY[a.type] || ""}">${esc(a.type)}</span>
      vcan${a.bus} ${hex(a.id)} ×${a.count} — ${esc(a.text)}
      ${a.q ? '<span class="q">→ quarantined</span>' : ""}</li>`).join("");
  lastAlertSeq = newest;
}

// Alert texts can carry attacker-chosen strings (e.g. the name a head unit
// gave itself): never let them become markup.
function esc(s) {
  return String(s).replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c]));
}

function setActive(selector, attr, value) {
  document.querySelectorAll(selector).forEach((b) => b.classList.toggle("on", Number(b.dataset.v) === value));
}

function setRange(id, value, label) {
  const el = $(id);
  if (document.activeElement !== el) el.value = value;
  $(id + "-val").textContent = label != null ? label : value;
}

function renderComfort() {
  const hu = view.hu;
  const hv = view.signals.HVAC_Status;
  $("c-cabin").textContent = hv ? hv.CabinTemp.toFixed(1) + "°" : "–";
  $("c-target").textContent = hu.hvac.TargetTemp.toFixed(1) + "°";
  setRange("c-fan", hu.hvac.FanLevel);
  document.querySelector('[data-hvac-toggle="AcOn"]').classList.toggle("on", !!hu.hvac.AcOn);
  document.querySelector('[data-hvac-toggle="Recirc"]').classList.toggle("on", !!hu.hvac.Recirc);
  setActive("[data-hvac-set]", "AirMode", hu.hvac.AirMode);
  $("c-comp").textContent = hv ? hv.CompressorPower.toFixed(0) + " W" : "–";
  const eng = view.signals.ECM_Engine;
  $("c-out").textContent = eng ? eng.OutsideTemp.toFixed(1) + "°C" : "–";

  const au = view.signals.AUDIO_Status;
  $("a-eff").textContent = au ? au.EffectiveVolume.toFixed(0) : "–";
  setRange("a-vol", hu.audio.Volume);
  setRange("a-bass", hu.audio.Bass, (hu.audio.Bass > 0 ? "+" : "") + hu.audio.Bass + " dB");
  setRange("a-treble", hu.audio.Treble, (hu.audio.Treble > 0 ? "+" : "") + hu.audio.Treble + " dB");
  setActive("[data-audio-set]", "Source", hu.audio.Source);
  document.querySelector('[data-audio-toggle="Mute"]').classList.toggle("on", !!hu.audio.Mute);
  document.querySelector('[data-audio-toggle="SpeedComp"]').classList.toggle("on", !!hu.audio.SpeedComp);
}

function renderSystem(s) {
  const svc = s.services || [];
  document.querySelector("#services tbody").innerHTML = svc.map((x) => `
    <tr><td>${x.name}</td><td class="st-${x.state}">${x.state}</td><td>${x.pid || "–"}</td>
    <td>${x.restarts}</td><td>${x.beat_ms ? x.beat_ms + " ms ago" : "–"}</td></tr>`).join("");
  const names = ["vcan0 chassis", "vcan1 comfort", "vcan2 rear zone"];
  document.querySelector("#buses tbody").innerHTML = (s.buses || []).map((b, i) => b ? `
    <tr><td>${names[i]}</td><td>${b.frames}</td><td>${b.net}</td><td>${b.overruns}</td><td>${b.readers}</td></tr>` : "").join("");
  const gw = s.gw;
  if (gw) {
    $("drops").textContent = `gateway drops — unknown ${gw.drop_unknown} · quarantine ${gw.drop_quarantine}` +
      ` · firewall ${gw.drop_firewall} · quarantined now: ${gw.quarantined.length ? gw.quarantined.map(hex).join(" ") : "none"}`;
  }
  $("events").innerHTML = view.events.map((e) =>
    `<li>${new Date(e.t * 1000).toLocaleTimeString()} — ${esc(e.text)}</li>`).join("");
}

// ---- latency chart: log scale, 2 series + deadline -----------------------------------------
const chart = $("chart");
const LOG_MIN = 1, LOG_MAX = 7; // 10 µs .. 10 s
let hoverX = null;

function drawChart() {
  if (!view) return;
  const dpr = window.devicePixelRatio || 1;
  const w = chart.clientWidth, h = 220;
  if (chart.width !== w * dpr) { chart.width = w * dpr; chart.height = h * dpr; }
  const ctx = chart.getContext("2d");
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, w, h);

  const pad = { l: 52, r: 112, t: 8, b: 20 };
  const pw = w - pad.l - pad.r, ph = h - pad.t - pad.b;
  const hist = view.history;
  const n = 300;
  const x = (i) => pad.l + (i / (n - 1)) * pw;
  const y = (v) => pad.t + ph - ((Math.log10(Math.max(v, 10)) - LOG_MIN) / (LOG_MAX - LOG_MIN)) * ph;

  // recessive grid + axis labels
  ctx.font = "11px system-ui"; ctx.fillStyle = COLOR.text2; ctx.strokeStyle = COLOR.border; ctx.lineWidth = 1;
  ["10 µs", "100 µs", "1 ms", "10 ms", "100 ms", "1 s", "10 s"].forEach((label, k) => {
    const yy = y(10 ** (k + 1));
    ctx.beginPath(); ctx.moveTo(pad.l, yy); ctx.lineTo(pad.l + pw, yy); ctx.stroke();
    ctx.textAlign = "right"; ctx.fillText(label, pad.l - 8, yy + 4);
  });
  ctx.textAlign = "left";
  ctx.fillText("−30 s", pad.l, h - 4);
  ctx.textAlign = "right"; ctx.fillText("now", pad.l + pw, h - 4);

  // deadline
  ctx.setLineDash([3, 3]); ctx.strokeStyle = COLOR.text2;
  ctx.beginPath(); ctx.moveTo(pad.l, y(1000)); ctx.lineTo(pad.l + pw, y(1000)); ctx.stroke();
  ctx.setLineDash([]);

  const off = n - hist.length;
  for (const dom of ["comfort", "safety"]) {
    ctx.strokeStyle = COLOR[dom]; ctx.lineWidth = 2; ctx.lineJoin = "round";
    ctx.beginPath();
    let pen = false, last = null;
    hist.forEach((p, i) => {
      const v = p[dom] && p[dom].avg;
      if (v == null) { pen = false; return; }
      const xx = x(i + off), yy = y(v);
      pen ? ctx.lineTo(xx, yy) : ctx.moveTo(xx, yy);
      pen = true; last = [xx, yy, v];
    });
    ctx.stroke();
    if (last) { // direct label at the line end
      ctx.fillStyle = COLOR.text2; ctx.textAlign = "left"; ctx.font = "11px system-ui";
      ctx.fillText(`${dom} ${us(last[2])}`, last[0] + 6, last[1] + (dom === "safety" ? 12 : -4));
    }
  }

  // hover crosshair + tooltip
  const tip = $("tip");
  if (hoverX == null || hoverX < pad.l || hoverX > pad.l + pw) { tip.hidden = true; return; }
  const i = Math.round(((hoverX - pad.l) / pw) * (n - 1)) - off;
  const p = hist[i];
  if (!p) { tip.hidden = true; return; }
  ctx.strokeStyle = COLOR.text2; ctx.lineWidth = 1;
  ctx.beginPath(); ctx.moveTo(x(i + off), pad.t); ctx.lineTo(x(i + off), pad.t + ph); ctx.stroke();
  for (const dom of ["safety", "comfort"]) {
    const v = p[dom] && p[dom].avg;
    if (v == null) continue;
    ctx.fillStyle = COLOR[dom]; ctx.strokeStyle = "#191919"; ctx.lineWidth = 2;
    ctx.beginPath(); ctx.arc(x(i + off), y(v), 4, 0, 7); ctx.fill(); ctx.stroke();
  }
  const ago = ((hist.length - 1 - i) / 10).toFixed(1);
  const fmt = (d) => p[d] && p[d].avg != null ? `avg ${us(p[d].avg)} · p99 &lt;${us(p[d].p99)}` : "no frames";
  tip.innerHTML = `${ago} s ago<br><i class="sw safety"></i>safety ${fmt("safety")}<br><i class="sw comfort"></i>comfort ${fmt("comfort")}`;
  tip.style.left = x(i + off) + "px"; tip.style.top = pad.t + 40 + "px";
  tip.hidden = false;
}

chart.addEventListener("mousemove", (e) => { hoverX = e.offsetX; drawChart(); });
chart.addEventListener("mouseleave", () => { hoverX = null; drawChart(); });
window.addEventListener("resize", drawChart);

// ---- controls -------------------------------------------------------------------------
document.addEventListener("click", (e) => {
  const b = e.target.closest("button");
  if (!b || !view) return;
  const hu = view.hu;
  if (b.dataset.post) post(b.dataset.post, JSON.parse(b.dataset.body || "{}"));
  else if (b.dataset.attack) post("/api/attack", { name: b.dataset.attack });
  else if (b.dataset.hvacStep) {
    const t = Math.min(30, Math.max(16, hu.hvac.TargetTemp + Number(b.dataset.hvacStep)));
    post("/api/hvac", { TargetTemp: t });
  } else if (b.dataset.hvacToggle) post("/api/hvac", { [b.dataset.hvacToggle]: hu.hvac[b.dataset.hvacToggle] ? 0 : 1 });
  else if (b.dataset.hvacSet) post("/api/hvac", { [b.dataset.hvacSet]: Number(b.dataset.v) });
  else if (b.dataset.audioToggle) post("/api/audio", { [b.dataset.audioToggle]: hu.audio[b.dataset.audioToggle] ? 0 : 1 });
  else if (b.dataset.audioSet) post("/api/audio", { [b.dataset.audioSet]: Number(b.dataset.v) });
});
document.querySelectorAll("input[data-hvac]").forEach((el) =>
  el.addEventListener("change", () => post("/api/hvac", { [el.dataset.hvac]: Number(el.value) })));
document.querySelectorAll("input[data-audio]").forEach((el) =>
  el.addEventListener("change", () => post("/api/audio", { [el.dataset.audio]: Number(el.value) })));

connect();
