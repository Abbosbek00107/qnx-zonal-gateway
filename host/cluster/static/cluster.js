// ZGW cluster renderer. All decisions (trusted speed source, freshness, lamps,
// odometer) are made by zgw-cluster on QNX; this file only draws the frame.
"use strict";

const $ = (id) => document.getElementById(id);
const MAX_KMH = 180;
const SWEEP = 260;            // degrees of the speed arc
const START = 90 + (360 - SWEEP) / 2;
const CX = 200, CY = 190, R = 165;
const SIGNAL_TIMEOUT_MS = 600; // no frame from QNX for this long -> "no signal"

// ---- static drawing --------------------------------------------------------
function polar(deg, r) {
  const a = (deg * Math.PI) / 180;
  return [CX + r * Math.cos(a), CY + r * Math.sin(a)];
}
function arcPath(r) {
  const [x0, y0] = polar(START, r);
  const [x1, y1] = polar(START + SWEEP, r);
  return `M${x0} ${y0} A${r} ${r} 0 1 1 ${x1} ${y1}`;
}
$("arc-bg").setAttribute("d", arcPath(R));
$("arc").setAttribute("d", arcPath(R));
const ARC_LEN = $("arc").getTotalLength();
$("arc").style.strokeDasharray = `${ARC_LEN}`;
$("arc").style.strokeDashoffset = `${ARC_LEN}`;
{
  const g = $("ticks");
  for (let v = 0; v <= MAX_KMH; v += 20) {
    const deg = START + (SWEEP * v) / MAX_KMH;
    const [x0, y0] = polar(deg, R - 18);
    const [x1, y1] = polar(deg, R - 28);
    const [tx, ty] = polar(deg, R - 46);
    g.insertAdjacentHTML("beforeend",
      `<line x1="${x0}" y1="${y0}" x2="${x1}" y2="${y1}"/><text x="${tx}" y="${ty + 5}">${v}</text>`);
  }
}

function fitStage() {
  const s = Math.min(window.innerWidth / 1640, window.innerHeight / 640);
  $("stage").style.transform = `scale(${s})`;
}
window.addEventListener("resize", fitStage);
fitStage();

const tickClock = () => { $("clock").textContent = new Date().toTimeString().slice(0, 5); };
tickClock();
setInterval(tickClock, 1000);

// ---- frame rendering ---------------------------------------------------------
const num = (v, digits = 0) => (v === null || v === undefined ? "--" : Number(v).toFixed(digits));
const lamp = (id, on) => $(id).classList.toggle("on", !!on);

function render(f) {
  // speed
  const deg = f.speed === null ? 0 : Math.min(f.speed, MAX_KMH) / MAX_KMH;
  $("speed").textContent = f.speed === null ? "--" : Math.round(f.speed);
  $("arc").style.strokeDashoffset = `${ARC_LEN * (1 - deg)}`;
  const degraded = f.speed_src === "wheels";
  $("arc").classList.toggle("degraded", degraded);
  $("src").textContent = f.speed === null ? "speed source lost"
    : degraded ? "backup source: ESC wheel speeds" : "";

  // gear, mode, conditions
  [...$("gears").children].forEach((b) => {
    b.classList.toggle("on", b.textContent === f.gear);
    b.classList.toggle("r", b.textContent === "R");
  });
  const mode = $("mode");
  mode.textContent = f.mode ?? "--";
  mode.className = "mode " + (f.mode || "").toLowerCase();
  const hyb = $("hyb");
  hyb.textContent = f.hybrid ?? "--";
  hyb.className = "hyb " + (f.hybrid || "").toLowerCase();
  $("outside").textContent = `${num(f.outside, 0)} °C`;

  // power meter: -60 kW (charge) .. +100 kW (drive); zero at 37.5 %
  const kw = f.power_kw ?? 0;
  $("p-drive").style.width = `${Math.max(0, Math.min(kw, 100)) * 0.625}%`;
  $("p-regen").style.width = `${Math.max(0, Math.min(-kw, 60)) * 0.625}%`;
  $("p-kw").textContent = `${num(f.power_kw)} kW`;

  // trip computer
  const t = f.trip || {};
  $("t-dur").textContent = t.duration_s == null ? "--" : Math.floor(t.duration_s / 60);
  $("t-dist").textContent = num(t.distance_km, 1);
  $("t-avg").textContent = num(t.avg_kmh, 0);
  $("t-kwh").textContent = num(t.kwh_100km, 1);
  $("odo").textContent = f.odo_km == null ? "--" : Math.floor(f.odo_km).toLocaleString("en-US");

  // tyres
  for (const w of ["FL", "FR", "RL", "RR"]) {
    const v = f.tpms ? f.tpms[w] : null;
    const low = f.tpms ? (f.tpms.low >> ["FL", "FR", "RL", "RR"].indexOf(w)) & 1 : 0;
    $(`p-${w}`).innerHTML = v ? `${v[0].toFixed(1)}<small>bar</small>` : "--<small>bar</small>";
    $(`p-${w}`).classList.toggle("low", !!low);
    $(`w-${w}`).setAttribute("class", "tyre " + (v ? (low ? "low" : "ok") : ""));
  }
  $("tyre-temp").textContent = f.tpms ? `${f.tpms.FL[1]} °C` : "no data";

  // doors (zone controller), as decided by zgw-cluster
  const cab = f.cabin || { doors: 0, unbelted: 0, chime: 0 };
  const L0 = f.lamps || {};
  ["FL", "FR", "RL", "RR", "Tailgate"].forEach((d, i) => {
    const el = $(`d-${d}`), open = (cab.doors >> i) & 1;
    el.classList.toggle("open", !!open);
    el.classList.toggle("moving", L0.door === 2);
    const [hx, hy] = el.dataset.hinge.split(" ");
    el.setAttribute("transform", !open ? "" : d === "Tailgate" ? "translate(0 8)"
      : `rotate(${el.dataset.swing} ${hx} ${hy})`);
  });
  setChime(cab.chime || 0);

  // energy
  $("soc").textContent = num(f.soc, 0);
  $("soc-bar").style.width = `${f.soc ?? 0}%`;
  $("r-ev").textContent = num(f.range_ev);
  $("fuel").textContent = num(f.fuel);
  $("fuel-bar").style.width = `${f.fuel ?? 0}%`;
  $("r-fuel").textContent = num(f.range_fuel);
  $("r-total").textContent = f.range_ev == null ? "--" : f.range_ev + (f.range_fuel ?? 0);

  // warning lamps
  const L = f.lamps || {};
  lamp("l-ready", L.ready);
  lamp("l-brake", L.brake);
  lamp("l-abs", L.abs);
  lamp("l-tpms", L.tpms);
  lamp("l-security", L.security);
  lamp("l-speed", L.speed_fault);
  lamp("l-fuel", L.low_fuel);
  lamp("l-belt", L.belt);
  lamp("l-door", L.door);
  lamp("l-lock", cab.locked);
  lamp("l-hazard", cab.hazard);
  $("l-belt").classList.remove("l1", "l2", "l3");
  if (L.belt) $("l-belt").classList.add(`l${L.belt}`);
  $("l-door").classList.remove("l1", "l2");
  if (L.door) $("l-door").classList.add(`l${L.door}`);

  // one banner, most severe first
  const b = $("banner");
  const tr = f.trust || {};
  const DOOR = { 0: "front left", 1: "front right", 2: "rear left", 3: "rear right", 4: "tailgate" };
  const openDoors = Object.keys(DOOR).filter((i) => (cab.doors >> i) & 1).map((i) => DOOR[i]);
  const who = (cab.unbelted & 1 ? ["driver"] : []).concat(cab.unbelted & 2 ? ["passenger"] : []);
  if (cab.crash) {
    b.className = "crash";
    b.textContent = `CRASH · doors unlocked · hazard lights on · audio muted · ` +
      `BCM responded in ${(cab.crash_us / 1000).toFixed(1)} ms · emergency call`;
  } else if (L.door === 2) {
    b.className = "crit";
    b.textContent = `Door open while driving: ${openDoors.join(", ")}`;
  } else if (L.security) {
    b.className = "crit";
    b.textContent = `Network attack detected (${tr.last_alert || "IDS"})` +
      (degraded ? " · speed from backup source" : " · display data verified");
  } else if (L.belt >= 2) {
    b.className = "crit";
    b.textContent = `Fasten seat belt: ${who.join(" and ") || "no data from the airbag unit"}`;
  } else if (L.tpms) {
    const names = { FL: "front left", FR: "front right", RL: "rear left", RR: "rear right" };
    const low = ["FL", "FR", "RL", "RR"].filter((w, i) => (f.tpms.low >> i) & 1).map((w) => names[w]);
    b.className = "warn";
    b.textContent = `Low tyre pressure: ${low.join(", ")}`;
  } else if (L.speed_fault) {
    b.className = "warn";
    b.textContent = f.speed === null ? "Speed signal lost" : "Speed signal degraded · using ESC wheel speeds";
  } else if (L.door === 1) {
    b.className = "warn";
    b.textContent = `Open: ${openDoors.join(", ")}`;
  } else {
    b.className = "";
  }
  // data integrity: what QNX checked before this frame was allowed on screen
  const isrc = $("i-src");
  isrc.textContent = f.speed_src === "ecm" ? "ECM · E2E verified" : f.speed_src === "wheels" ? "ESC wheels (backup)" : "none";
  isrc.className = f.speed_src === "ecm" ? "ok" : "warn";
  const rej = (tr.e2e_rejected || 0) + (tr.counter_rejected || 0);
  $("i-rej").textContent = rej;
  $("i-rej").className = rej ? "warn" : "";
  const gw = f.gw;
  $("i-gw").textContent = gw ? `${gw.naive ? "NAIVE" : "prioritised"} · ${gw.miss} missed` : "no data";
  $("i-gw").className = gw && !gw.naive && gw.miss === 0 ? "ok" : "warn";
  $("qnx").classList.add("live");
}

// ---- chime: zgw-cluster decides the level (0 off, 1 slow, 2 fast), we only play it
let actx = null, chimeTimer = null, chimeLevel = 0;
function beep() {
  if (!actx) return;
  const o = actx.createOscillator(), g = actx.createGain(), t = actx.currentTime;
  o.frequency.value = 880;
  g.gain.setValueAtTime(0.12, t);
  g.gain.exponentialRampToValueAtTime(0.001, t + 0.18);
  o.connect(g).connect(actx.destination);
  o.start(t);
  o.stop(t + 0.2);
}
function setChime(level) {
  if (level === chimeLevel) return;
  chimeLevel = level;
  clearInterval(chimeTimer);
  if (level) chimeTimer = setInterval(beep, level === 2 ? 350 : 1000);
}
document.addEventListener("click", () => {   // browsers allow sound only after a click
  actx = actx || new AudioContext();
  actx.resume();
  $("sound").classList.add("on");
});

// ---- stream from QNX (via host/cluster/server.py) -----------------------------
let lastFrame = 0;
function connect() {
  const es = new EventSource("/events");
  es.onmessage = (e) => {
    lastFrame = performance.now();
    document.body.classList.remove("nosignal");
    render(JSON.parse(e.data));
  };
  es.onerror = () => { es.close(); setTimeout(connect, 1000); };
}
setInterval(() => {
  if (!location.search.includes("snapshot") && performance.now() - lastFrame > SIGNAL_TIMEOUT_MS)
    document.body.classList.add("nosignal");
}, 200);
if (location.search.includes("snapshot")) {
  // one synchronous frame, rendered before the page's load event (screenshots)
  document.body.classList.add("snap");
  const x = new XMLHttpRequest();
  x.open("GET", "/latest", false);
  x.send();
  const f = JSON.parse(x.responseText);
  if (f) render(f); else document.body.classList.add("nosignal");
} else {
  document.body.classList.add("nosignal");
  connect();
}
