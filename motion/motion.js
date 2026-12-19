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
  for (const b of document.querySelectorAll("[data-pose],[data-clamp],[data-flip],[data-n],#swap,#show,#off,#points")) b.disabled = !ready || busy;
  for (const b of document.querySelectorAll("[data-lift],[data-go]")) b.disabled = !ready || (busy && !remote);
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
      ready = true; lifts = tips = null; refresh(); return say("Connected. Ready to move");
    } catch { /* still starting */ }
  }
  await disconnect("The board did not answer. Press its reset button and try again");
}
async function disconnect(text) {
  if (!port) return;
  const p = port; port = null; ready = false; stopped = true; release();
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

// ---- probes, [left, right]. pos counts degrees downwards from where each one was first switched on ----
let lifts = null, remote = false;
const dir = JSON.parse(localStorage.getItem("liftDir") || "[1,-1]");      // per servo: GPIO18, GPIO19
let swapped = localStorage.getItem("liftSwap") === "1";                   // true: the left probe is on GPIO19
const servo = (k) => (swapped ? 1 - k : k);
async function liftBy(deg) {
  const d = [0, 0];
  if (lifts) deg.forEach((v, k) => { d[servo(k)] = v * dir[servo(k)]; });
  const now = (await ask({ msg_type: "lift", d }, "lift", 1500)).now;
  if (!lifts) { lifts = { start: now, pos: [0, 0], top: [0, 0], low: [0, 0] }; await wait(400); return; }   // first time: only switches them on
  for (const k of [0, 1]) {
    lifts.pos[k] = (now[servo(k)] - lifts.start[servo(k)]) * dir[servo(k)];
    lifts.top[k] = Math.min(lifts.top[k], lifts.pos[k]);
  }
}
async function liftTo(target) {
  for (let i = 0; i < 160; i++) {
    const d = target.map((t, k) => Math.max(-1, Math.min(1, t - lifts.pos[k])));
    if (d.every((v) => Math.abs(v) < 0.01)) return;
    check(); await liftBy(d); await wait(30);
  }
}
async function raise() {
  if (lifts && lifts.pos.some((p, k) => p - lifts.top[k] > 0.01)) { say("Raising the probes first"); await liftTo([...lifts.top]); }
  check();
}

// ---- arms. tips = where each probe tip was sent, mm from the bed centre, y away from you ----
const REST = [[-15.3, 9], [15.5, -9.2]], STEP = 1.5;
let tips = null;
// Remote control area: short of the fully stretched arms, and with the tips at least GAP mm apart sideways
const GAP = 12, inside = (k, t) => {
  const out = k ? t[0] - REST[1][0] : REST[0][0] - t[0], up = Math.abs(t[1] - REST[k][1]);
  return up <= 4.6 && out + up <= 3.1;
};
async function tipsTo(next) {
  await ask({ msg_type: "over", x1: next[0][0] + 25, y1: next[0][1] + 25, x2: next[1][0] + 25, y2: next[1][1] + 25, w: 50, h: 50, demo: true }, "moved", 8000);
}
async function follow(next, move) {   // the drawing moves with the arms, and goes back if the board refuses
  const old = tips; tips = next; draw();
  try { await move(); } catch (e) { tips = stopped ? null : old; draw(); throw e; }
}
async function arms(pose) {
  await raise();
  say(`Arms moving ${NAMES[pose]}`);
  const p = POSES[pose], next = p ? [[p[0], p[1]], [p[2], p[3]]] : REST.map((t) => [...t]);
  await follow(next, () => (p ? tipsTo(next) : ask({ msg_type: "park", demo: true }, "moved", 8000)));
  say(pose === "park" ? "Arms at the centre" : `Arms ${NAMES[pose]}`);
}
for (const b of document.querySelectorAll("[data-pose]")) b.onclick = () => run(() => arms(b.dataset.pose));

// ---- remote control: each arm and each probe moves only while its button or key is held ----
const SIDE = ["Left", "Right"], held = new Set();
const KEYS = { w: "g0,0,1", a: "g0,-1,0", s: "g0,0,-1", d: "g0,1,0", q: "l0,-1", e: "l0,1",
  ArrowUp: "g1,0,1", ArrowLeft: "g1,-1,0", ArrowDown: "g1,0,-1", ArrowRight: "g1,1,0", o: "l1,-1", l: "l1,1" };
const button = (c) => document.querySelector(c[0] === "g" ? `[data-go="${c.slice(1)}"]` : `[data-lift="${c.slice(1)}"]`);
function press(c) {
  if (!ready || (busy && !remote)) return;
  held.add(c); button(c).classList.add("on");
  if (!remote) { remote = true; run(drive).finally(() => { remote = false; release(); refresh(); }); }
}
function release(c) { for (const x of c ? [c] : [...held]) { held.delete(x); button(x).classList.remove("on"); } }
async function drive() {
  $("board").classList.add("live");
  const lowered = [false, false];
  try {
    if (!tips && [...held].some((c) => c[0] === "g")) await arms("park");   // start from a known place
    while (held.size) {
      check();
      const go = [[0, 0], [0, 0]], deg = [0, 0];
      for (const c of held) { const [k, x, y] = c.slice(1).split(",").map(Number); if (c[0] === "g") { go[k][0] += x; go[k][1] += y; } else deg[k] += x; }
      if (deg[0] || deg[1]) {
        say(deg.map((v, k) => v && `${SIDE[k]} probe ${v > 0 ? "down" : "up"}`).filter(Boolean).join(", "));
        await liftBy(deg); deg.forEach((v, k) => { if (v > 0) lowered[k] = true; }); await wait(40);
      } else if (go.flat().some(Boolean)) {
        await raise();
        say(go.map((g, k) => (g[0] || g[1]) && `${SIDE[k]} arm moving`).filter(Boolean).join(", "));
        const next = tips.map((t, k) => [t[0] + go[k][0] * STEP, t[1] + go[k][1] * STEP]);
        try { if (next[1][0] - next[0][0] < GAP) throw new Error("close");
          if (next.some((t, k) => go[k].some(Boolean) && !inside(k, t))) throw new Error("edge"); await tipsTo(next); tips = next; draw(); }
        catch (e) {
          if (stopped) tips = null;
          if (stopped || !ready || /no answer|busy/.test(e.message)) throw e;
          release(); say(/close/.test(e.message) ? "Stopped there: the arms would get too close" : "That is as far as the arm can go that way"); return;
        }
      } else await wait(30);
    }
    check(); say("Holding");
  } finally {
    if (lifts) lowered.forEach((v, k) => { if (v) lifts.low[k] = lifts.pos[k]; });   // the depth used by the automatic runs
    $("board").classList.remove("live");
  }
}
for (const b of document.querySelectorAll("[data-go],[data-lift]")) {
  const c = b.dataset.go ? `g${b.dataset.go}` : `l${b.dataset.lift}`, end = () => release(c);
  b.onpointerdown = (e) => { b.setPointerCapture(e.pointerId); press(c); };
  b.onpointerup = b.onpointercancel = b.onlostpointercapture = b.onblur = end;
  b.onkeydown = (e) => { if (e.key === " " || e.key === "Enter") { e.preventDefault(); press(c); } };
  b.onkeyup = (e) => { if (e.key === " " || e.key === "Enter") end(); };
}
addEventListener("keydown", (e) => {
  if (e.key === "Escape") return $("stop").click();
  const c = KEYS[e.key] || KEYS[e.key.toLowerCase()];
  if (!c || !ready || e.ctrlKey || e.altKey || e.metaKey) return;
  e.preventDefault(); press(c);
});
addEventListener("keyup", (e) => { const c = KEYS[e.key] || KEYS[e.key.toLowerCase()]; if (c) release(c); });
addEventListener("blur", () => release());
document.addEventListener("visibilitychange", () => { if (document.hidden) release(); });
const AFTER = "Hold Probe up before you move the arms";
for (const b of document.querySelectorAll("[data-flip]")) b.onclick = () => {
  const k = servo(+b.dataset.flip); dir[k] = -dir[k]; localStorage.setItem("liftDir", JSON.stringify(dir));
  lifts = null; say(`${SIDE[+b.dataset.flip]} probe reversed. ${AFTER}`);
};
$("swap").onclick = () => { swapped = !swapped; localStorage.setItem("liftSwap", swapped ? "1" : "0"); lifts = null; say(`Probes swapped. ${AFTER}`); };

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

// ---- test points on the 35 x 35 mm board, mm from its top left corner. All pairs checked against the arm clearance ----
const SIZE = 35, TP = { TP1: [4.5, 5.5], TP2: [4.5, 12.5], TP3: [30.5, 23.5], TP4: [30.5, 30.5] };
const PAIRS = [["TP1", "TP3"], ["TP1", "TP4"], ["TP2", "TP4"], ["TP2", "TP3"]];
const nudge = JSON.parse(localStorage.getItem("nudge") || "[[0,0],[0,0]]");
let at = 0, marks = PAIRS.map(() => "");
const deep = () => lifts && lifts.low.every((v, k) => v - lifts.top[k] >= 2);

$("board").innerHTML = `<rect width="${SIZE}" height="${SIZE}" rx="1" fill="#1f7a53"/>`
  + Object.entries(TP).map(([n, [x, y]]) => `<circle cx="${x}" cy="${y}" r="1.7" fill="#e9c46a"/><text x="${x < SIZE / 2 ? x + 4 : x - 4}" y="${y + 0.8}" text-anchor="${x < SIZE / 2 ? "start" : "end"}" fill="#fff">${n}</text>`).join("")
  + ["#2f6bff", "#d6336c"].map((c, k) => `<g class="tip" id="tip${k}"><circle r="2.6" fill="none" stroke="${c}" stroke-width=".7"/><circle class="dot" r="1" fill="${c}"/></g>`).join("");
function draw(down) {
  (tips || REST).forEach((t, k) => {
    const x = t[0] + SIZE / 2 - nudge[k][0], y = SIZE / 2 - t[1] - nudge[k][1];
    $(`tip${k}`).style.transform = `translate(${x}px,${y}px)`;
    $(`tip${k}`).querySelector(".dot").setAttribute("r", down ? 1.8 : 0.8);
  });
  $("pairs").innerHTML = PAIRS.map((p, i) => `<li class="${marks[i] === "Done" ? "done" : marks[i] ? "now" : ""}"><span>${p[0]} and ${p[1]}</span><span>${marks[i]}</span></li>`).join("");
  $("nudged").textContent = nudge.map((n, k) => `${k ? "right" : "left"} ${n[0]}, ${n[1]} mm`).join("; ");
}
async function goPair(i) {
  await raise();
  at = i;
  const next = PAIRS[i].map((n, k) => [TP[n][0] + nudge[k][0] - SIZE / 2, SIZE / 2 - TP[n][1] - nudge[k][1]]);
  say(`Arms moving to ${PAIRS[i].join(" and ")}`);
  await follow(next, () => tipsTo(next));
  say(`Arms above ${PAIRS[i].join(" and ")}`);
}
$("points").onclick = () => {
  if (!ready || busy) return;
  if (!deep()) return say("First hold Probe up for both probes, then hold Probe down until each pin just touches the board");
  run(async () => {
    marks = PAIRS.map(() => ""); draw();
    try {
      for (let i = 0; i < PAIRS.length; i++) {
        marks[i] = "Moving"; await goPair(i); await wait(400); check();
        marks[i] = "Probes down"; draw(true); say(`Probes down on ${PAIRS[i].join(" and ")}`); await liftTo([...lifts.low]);
        for (let n = 0; n < 8; n++) { check(); await wait(100); }
        await liftTo([...lifts.top]); marks[i] = "Done"; draw(); await wait(300); check();
      }
    } catch (e) { marks = marks.map((m) => (m === "Done" ? m : "")); draw(); throw e; }
    await arms("park"); say("All 4 pairs visited");
  });
};
for (const b of document.querySelectorAll("[data-n]")) b.onclick = () => run(async () => {
  const [k, dx, dy] = b.dataset.n.split(",").map(Number), old = [...nudge[k]];
  if (Math.abs(old[0] + dx) > 6 || Math.abs(old[1] + dy) > 6) return say("6 mm is the most this can shift. Check how the board sits");
  nudge[k] = [old[0] + dx, old[1] + dy];
  try { await goPair(at); } catch (e) { nudge[k] = old; draw(); throw e; }
  localStorage.setItem("nudge", JSON.stringify(nudge)); draw();
});

$("show").onclick = () => run(async () => {
  for (const p of ["park", "left", "right", "left", "right", "park", "forward", "back", "park"]) { await arms(p); for (let i = 0; i < 8; i++) { check(); await wait(100); } }
  if (deep()) for (let n = 0; n < 2; n++) {
    say("Probes down"); await liftTo([...lifts.low]); await wait(700);
    say("Probes up"); await liftTo([...lifts.top]); await wait(500);
  }
  say("Show finished");
});
$("off").onclick = () => run(async () => { await ask({ msg_type: "off" }, "off", 1500); lifts = tips = null; say("Servos off. The arms are loose now"); });
$("stop").onclick = () => { stopped = true; release(); send({ msg_type: "stop" }).catch(() => {}); say("Stopped"); };
$("connect").onclick = () => (ready ? disconnect() : connect());
refresh();
draw();
