// Motion demo: moves the real machine over USB. Positions are checked by the firmware before every move.
"use strict";
const $ = (id) => document.getElementById(id), wait = (ms) => new Promise((r) => setTimeout(r, ms));
const say = (t) => { $("say").textContent = t; };

// Where each probe tip goes, mm from the bed centre: left arm, right arm
const POSES = {
  left: [-18, 9, 10, -9], right: [-10, 9, 18, -9],
  forward: [-14, 12.5, 14, -5.5], back: [-14, 5.5, 14, -12.5],
};
const NAMES = { left: "left", right: "right", forward: "forward", back: "back", park: "to the centre" };

let port = null, writer = null, reader = null, ready = false, busy = false, stopped = false;
const waiting = [];

async function send(msg) { await writer.write(new TextEncoder().encode(JSON.stringify(msg) + "\n")); }
function ask(msg, type, ms) {
  return new Promise((ok, no) => {
    const w = { type, done(m) { clearTimeout(t); waiting.splice(waiting.indexOf(w), 1); m.error ? no(new Error(m.error)) : ok(m); } };
    const t = setTimeout(() => w.done({ error: "no answer from the board" }), ms);
    waiting.push(w);
    send(msg).catch((e) => w.done({ error: e.message }));
  });
}
async function listen() {
  const dec = new TextDecoder(); let buf = "";
  try {
    for (;;) {
      const { value, done } = await reader.read();
      if (done) break;
      buf += dec.decode(value, { stream: true });
      let i;
      while ((i = buf.indexOf("\n")) >= 0) {
        const line = buf.slice(0, i).trim(); buf = buf.slice(i + 1);
        let m; try { m = JSON.parse(line); } catch { continue; }
        waiting.find((w) => w.type === m.msg_type)?.done(m);
      }
    }
  } catch { /* unplugged */ }
  disconnect("The ESP32 was disconnected");
}

function refresh() {
  for (const b of document.querySelectorAll("[data-pose],[data-clamp],[data-flip],#show,#off")) b.disabled = !ready || busy;
  for (const b of document.querySelectorAll("[data-lift]")) b.disabled = !ready || (busy && !holding);
  $("stop").disabled = !ready;
  $("connect").textContent = ready ? "Disconnect" : "Connect";
}
async function connect() {
  if (!navigator.serial) return say("Use Chrome or Edge for this page");
  try {
    port = await navigator.serial.requestPort();
    await port.open({ baudRate: 115200 });
  } catch (e) { port = null; return say(e.name === "NotFoundError" ? "No port chosen" : "The USB port is in use. Close the other OpenFPT tabs"); }
  writer = port.writable.getWriter(); reader = port.readable.getReader(); listen();
  say("Connecting…");
  for (let i = 0; i < 10 && port; i++) {
    try {
      const h = await ask({ msg_type: "hello" }, "hello", 1000);
      const v = parseFloat((/preview (\d+\.\d+)/.exec(h.fw) || [])[1]);
      if (!(v >= 1.3)) { await disconnect(); return say("The board needs firmware 1.3 for this page"); }
      ready = true; lifts = null; refresh(); return say("Connected. Ready to move");
    } catch { /* still starting */ }
  }
  await disconnect("The board did not answer. Press its reset button and try again");
}
async function disconnect(text) {
  if (!port) return;
  const p = port; port = null; ready = false; stopped = true;
  try { await reader.cancel(); } catch {} try { reader.releaseLock(); } catch {}
  try { writer.releaseLock(); } catch {} try { await p.close(); } catch {}
  refresh(); say(text || "Disconnected");
}

async function run(work) {
  if (!ready || busy) return;
  busy = true; stopped = false; refresh();
  try { await work(); } catch (e) { say(stopped ? "Stopped" : `Stopped: ${e.message}`); }
  busy = false; refresh();
}
const check = () => { if (stopped) throw new Error("stopped"); };

// ---- probes: pos counts degrees downwards from the highest point used so far ----
let lifts = null, holding = false;
const dir = JSON.parse(localStorage.getItem("liftDir") || "[1,-1]");
async function liftBy(deg) {
  const r = await ask({ msg_type: "lift", d: lifts ? [deg * dir[0], deg * dir[1]] : [0, 0] }, "lift", 1500);
  if (!lifts) { lifts = { pos: 0, top: 0, low: 0 }; await wait(400); return r; }   // first time: only switches them on
  lifts.pos += deg; lifts.top = Math.min(lifts.top, lifts.pos); lifts.low = Math.max(lifts.low, lifts.pos);
  return r;
}
async function liftTo(target) {
  while (Math.abs(target - lifts.pos) > 0.01) { check(); await liftBy(Math.sign(target - lifts.pos)); await wait(30); }
}

async function arms(pose) {
  if (lifts && lifts.pos > lifts.top) { say("Raising the probes first"); await liftTo(lifts.top); }
  check();
  say(`Arms moving ${NAMES[pose]}`);
  const p = POSES[pose];
  await ask(p ? { msg_type: "over", x1: p[0] + 25, y1: p[1] + 25, x2: p[2] + 25, y2: p[3] + 25, w: 50, h: 50, demo: true } : { msg_type: "park", demo: true }, "moved", 8000);
  say(pose === "park" ? "Arms at the centre" : `Arms ${NAMES[pose]}`);
}

for (const b of document.querySelectorAll("[data-pose]")) b.onclick = () => run(() => arms(b.dataset.pose));

for (const b of document.querySelectorAll("[data-lift]")) {
  const start = () => {
    if (holding) return;
    run(async () => {
      holding = true; refresh();
      say(+b.dataset.lift > 0 ? "Probes moving down" : "Probes moving up");
      try { while (holding) { check(); await liftBy(+b.dataset.lift); await wait(40); } } finally { holding = false; }
      say("Probes holding");
    });
  };
  const end = () => { holding = false; };
  b.onpointerdown = (e) => { b.setPointerCapture(e.pointerId); start(); };
  b.onpointerup = b.onpointercancel = b.onlostpointercapture = end;
  b.onkeydown = (e) => { if ((e.key === " " || e.key === "Enter") && !e.repeat) start(); };
  b.onkeyup = b.onblur = end;
}
addEventListener("blur", () => { holding = false; });
for (const b of document.querySelectorAll("[data-flip]")) b.onclick = () => {
  const k = +b.dataset.flip; dir[k] = -dir[k]; localStorage.setItem("liftDir", JSON.stringify(dir));
  if (lifts) lifts = { pos: 0, top: 0, low: 0 };
  say(`GPIO${18 + k} reversed`);
};

const clamp = (a) => run(async () => {
  let keep;
  if (a === "close") { $("closed").hidden = false; keep = setInterval(() => send({ msg_type: "clamp_keep" }).catch(() => {}), 200); }
  say(a === "close" ? "Clamps moving in. Click Closed when they touch the board" : "Clamps opening");
  try {
    const r = await ask({ msg_type: "clamp", action: a }, "clamp_status", 20000);
    say({ firm: "Clamps closed and holding", open: "Clamps open. Place the board" }[r.state] || `Clamps stopped: ${r.reason}`);
  } finally { clearInterval(keep); $("closed").hidden = true; }
});
for (const b of document.querySelectorAll("[data-clamp]")) b.onclick = () => clamp(b.dataset.clamp);
$("closed").onclick = () => send({ msg_type: "clamp", action: "stop" }).catch(() => {});

$("show").onclick = () => run(async () => {
  for (const p of ["park", "left", "right", "left", "right", "park", "forward", "back", "park"]) { await arms(p); for (let i = 0; i < 8; i++) { check(); await wait(100); } }
  if (lifts && lifts.low - lifts.top >= 2) for (let n = 0; n < 2; n++) {
    say("Probes down"); await liftTo(lifts.low); await wait(700);
    say("Probes up"); await liftTo(lifts.top); await wait(500);
  }
  say("Show finished");
});
$("off").onclick = () => run(async () => { await ask({ msg_type: "off" }, "off", 1500); lifts = null; say("Servos off. The arms are loose now"); });
$("stop").onclick = () => { stopped = true; holding = false; send({ msg_type: "stop" }).catch(() => {}); say("Stopped"); };
$("connect").onclick = () => (ready ? disconnect() : connect());
refresh();
