// Dashboard controller: setup cards, test run (clamp -> probe each pair -> unclamp), live results.

"use strict";

const $ = (id) => document.getElementById(id);

const state = {
  mode: "usb",          // "usb" | "sim"
  ctl: null,            // connected controller
  board: null,
  plan: null,
  running: false,
  stopRequested: false,
  clamp: "open",
  jobId: 100,
  startedAt: null,
  finishedAt: null,
};

const view = new BoardView($("boardWrap"));

// ---------------- small helpers ----------------

function toast(text, ms = 3200) {
  const t = $("toast");
  t.textContent = text;
  t.classList.add("show");
  clearTimeout(toast._t);
  toast._t = setTimeout(() => t.classList.remove("show"), ms);
}

function setChip(id, text, level) {
  const c = $(id);
  c.className = "chip" + (level ? " " + level : "");
  c.lastElementChild.textContent = text;
  c.title = text;
}

function log(dir, text) {
  const box = $("log");
  const line = document.createElement("div");
  line.className = dir;
  const time = new Date().toLocaleTimeString();
  line.textContent = `${time} ${dir === "out" ? "→" : dir === "in" ? "←" : "•"} ${text}`;
  box.appendChild(line);
  while (box.childElementCount > 400) box.firstChild.remove();
  box.scrollTop = box.scrollHeight;
}

function cfg() {
  return {
    clampX: parseFloat($("clampX").value) || 0,
    clampY: parseFloat($("clampY").value) || 0,
    threshold: parseFloat($("threshold").value) || 1.65,
    minTip: parseFloat($("minTip").value) || 0,
  };
}

// Wait for a controller message that matches, or time out.
function waitFor(match, timeoutMs, what) {
  return new Promise((resolve, reject) => {
    const ctl = state.ctl;
    const onMsg = (e) => { if (match(e.detail)) { done(); resolve(e.detail); } };
    const timer = setTimeout(() => { done(); reject(new Error(`No reply from controller (${what})`)); }, timeoutMs);
    const stopTimer = setInterval(() => { if (state.stopRequested) { done(); reject(new Error("stopped")); } }, 100);
    function done() { clearTimeout(timer); clearInterval(stopTimer); ctl.removeEventListener("message", onMsg); }
    ctl.addEventListener("message", onMsg);
  });
}

// ---------------- 1. controller ----------------

function setMode(mode) {
  if (state.ctl) return toast("Disconnect first to switch");
  state.mode = mode;
  $("modeUsb").classList.toggle("on", mode === "usb");
  $("modeSim").classList.toggle("on", mode === "sim");
  $("usbFields").hidden = mode !== "usb";
  $("simFields").hidden = mode !== "sim";
  $("serialNote").textContent = mode === "usb"
    ? (Controllers.SerialController.supported()
        ? "Plug the ESP32-C6 into this computer by USB, then pick its port. Messages are JSON lines (see the log below)."
        : "This browser has no Web Serial. Use Chrome or Edge, or switch to the simulator.")
    : "The simulator answers like the firmware, with arm travel time and ADC noise, so you can try a full run without hardware.";
}

async function connect() {
  try {
    const ctl = state.mode === "usb" ? new Controllers.SerialController() : new Controllers.SimulatedController();
    ctl.addEventListener("log", (e) => log(e.detail.dir, e.detail.text));
    ctl.addEventListener("message", (e) => onControllerMessage(e.detail));
    ctl.addEventListener("disconnect", () => { toast("Controller disconnected"); disconnect(); });
    $("linkStatus").textContent = "Connecting…";
    state.gotHello = false;
    const label = await ctl.connect(parseInt($("baud").value, 10));
    state.ctl = ctl;
    if (!state.gotHello) $("linkStatus").textContent = `${label}: waiting for the board to answer`;
    setTimeout(() => {
      if (state.ctl === ctl && !state.gotHello) $("linkStatus").textContent = "USB is connected, but the program on the board does not answer. Upload the flying_probe firmware, then connect again";
    }, 4000);
    setChip("chipLink", state.mode === "usb" ? "ESP32-C6: port open" : "Simulator: connected", "warn");
    $("btnConnect").hidden = true;
    $("btnDisconnect").hidden = false;
    if (state.mode === "sim" && state.board) ctl.loadBoard(state.board, state.plan, $("faultMode").value);
    log("sys", `Connected (${label})`);
    refreshRunButton();
  } catch (e) {
    $("linkStatus").textContent = "Not connected";
    if (e && e.name !== "NotFoundError") toast(`Could not connect: ${e.message || e}`);
  }
}

async function disconnect() {
  if (state.running) await stopRun();
  try { await state.ctl?.disconnect(); } catch {}
  state.ctl = null;
  $("linkStatus").textContent = "Not connected";
  setChip("chipLink", "Controller: not connected");
  WifiCard.reset();
  $("btnConnect").hidden = false;
  $("btnDisconnect").hidden = true;
  refreshRunButton();
}

function onControllerMessage(msg) {
  WifiCard.onMessage(msg);
  if (msg.msg_type === "hello") {
    state.gotHello = true;
    state.ctl?.send({ msg_type: "wifi_get" });
    $("linkStatus").textContent = `${msg.board || "ESP32-C6"} ready (${msg.fw || "firmware"})`;
    setChip("chipLink", `${(msg.board || "ESP32-C6").replace(" (simulated)", "")}: ready${state.mode === "sim" ? " (sim)" : ""}`, "ok");
  }
  if (msg.msg_type === "clamp_status") setClampState(msg.state, msg.reason);
}

function setClampState(s, reason) {
  state.clamp = s;
  const text = { open: "Clamp: open", opening: "Clamp: opening", closing: "Clamp: closing", firm: "Clamp: board held", not_firm: reason ? `Clamp: ${reason}` : "Clamp: not firm, reseat the board" }[s] || `Clamp: ${s}`;
  setChip("chipClamp", text, s === "firm" ? "ok" : s === "not_firm" ? "warn" : s === "open" ? "" : "warn");
  $("clampText").textContent = text;
  view.setClamp(s);
}

// ---------------- 2. board import ----------------

async function importFiles(files) {
  try {
    const board = await BoardImport.importBoardFiles(files);
    loadBoard(board);
    toast(`Loaded ${board.fileLabel}: ${board.pads.length} pads, ${board.nets.length} nets`);
  } catch (e) {
    toast(e.message || String(e), 6000);
    log("sys", `Import failed: ${e.message || e}`);
  }
}

async function loadSample() {
  try {
    const res = await fetch("samples/bridge_board.kicad_pcb");
    if (!res.ok) throw new Error("sample not found");
    const text = await res.text();
    loadBoard(BoardImport.parseKicadPcb(text, "bridge_board.kicad_pcb"));
  } catch (e) {
    toast("The sample needs the page served over http (run serve.py). " + (e.message || ""), 6000);
  }
}

function loadBoard(board) {
  if (state.running) return toast("Stop the test before loading another board");
  board.fileLabel = board.fileLabel || board.name;
  state.board = board;
  replan();
  setChip("chipFile", board.fileLabel, "ok");
  log("sys", `Board ${board.fileLabel}: ${board.outline.width.toFixed(2)} × ${board.outline.height.toFixed(2)} mm, ${board.pads.length} pads, ${board.nets.length} nets`);
}

function replan() {
  const board = state.board;
  if (!board) return;
  const c = cfg();
  state.plan = TestPlan.buildTestPlan(board, { minTipSpacing: c.minTip });
  if (state.ctl && state.mode === "sim") state.ctl.loadBoard(board, state.plan, $("faultMode").value);

  const o = board.outline;
  const diag = Math.hypot(o.width, o.height);
  const fits = diag >= 30 && diag <= 114;
  const facts = $("facts");
  facts.innerHTML = "";
  const add = (k, v, cls) => {
    const li = document.createElement("li");
    li.innerHTML = `<span></span><span class="${cls || ""}"></span>`;
    li.firstChild.textContent = k;
    li.lastChild.textContent = v;
    facts.appendChild(li);
  };
  add("Board size", `${o.width.toFixed(1)} × ${o.height.toFixed(1)} mm`);
  add("Diagonal (clamp travel 30–114 mm)", `${diag.toFixed(1)} mm ${fits ? "✓ fits" : "✗ out of range"}`, fits ? "" : "warnline");
  add("Pads / nets", `${board.pads.length} / ${board.nets.length}`);
  const p = state.plan;
  add("Tests planned", `${p.tests.length} (${p.tests.filter((t) => t.kind === "continuity").length} continuity, ${p.tests.filter((t) => t.kind === "isolation").length} isolation)`);
  if (!p.usingTestPoints) add("Probe targets", "No TPx test points: using component pads");
  if (p.skipped.length) add("Skipped pairs", `${p.skipped.length} (pads closer than ${c.minTip} mm)`, "warnline");
  if (p.truncated) add("Note", "Test list capped at 120 pairs", "warnline");

  view.load(board, p);
  renderResults();
  updateSummary();
  refreshRunButton();
}

// ---------------- 3. run ----------------

function refreshRunButton() {
  const b = $("btnRun");
  if (state.running) { b.textContent = "Stop test"; b.className = "danger"; b.disabled = false; return; }
  b.textContent = "Start test";
  b.className = "";
  b.disabled = !(state.ctl && state.plan && state.plan.tests.length);
  b.title = !state.ctl ? "Connect the controller first" : !state.plan ? "Import a board first" : "";
  const has = state.plan && state.plan.tests.some((t) => t.status !== "waiting");
  $("btnCsv").disabled = !has;
  $("btnJson").disabled = !has;
}

async function startRun() {
  const { board, plan } = state;
  const c = cfg();
  for (const t of plan.tests) { t.status = "waiting"; t.voltage = null; t.foundPad = null; t.why = null; }
  if (state.mode === "sim") state.ctl.loadBoard(board, plan, $("faultMode").value);
  state.running = true;
  state.stopRequested = false;
  state.startedAt = new Date();
  state.finishedAt = null;
  refreshRunButton();
  renderResults();
  updateSummary();
  view.update();

  try {
    // clamp the board before any probe moves
    $("probeText").textContent = "Probes raised, waiting for the clamp";
    await state.ctl.send({ msg_type: "clamp", action: "close" });
    const cs = await waitFor((m) => m.msg_type === "clamp_status" && (m.state === "firm" || m.state === "not_firm"), 10000, "clamp");
    if (cs.state !== "firm") throw new Error(cs.reason ? `Controller refused to clamp: ${cs.reason}` : "Clamp did not get a firm hold: reseat the board and start again");

    for (const t of plan.tests) {
      if (state.stopRequested) break;
      await runPair(t, c);
    }
  } catch (e) {
    if (e.message !== "stopped") { toast(e.message, 6000); log("sys", e.message); }
    const cur = plan.tests.find((t) => t.status === "testing");
    if (cur) { cur.status = "error"; cur.why = e.message === "stopped" ? "Stopped" : e.message; }
  }

  // raise and park probes, open the clamp
  view.parkProbes();
  $("probeText").textContent = "Probes parked";
  try {
    await state.ctl?.send({ msg_type: "clamp", action: "open" });
    await waitFor((m) => m.msg_type === "clamp_status" && m.state === "open", 6000, "clamp open").catch(() => {});
  } catch {}
  state.running = false;
  state.finishedAt = new Date();
  view.update();
  renderResults();
  updateSummary();
  refreshRunButton();
  const faults = plan.tests.filter((t) => ["broken", "short", "wrong"].includes(t.status)).length;
  if (!state.stopRequested) toast(faults ? `Test done: ${faults} fault${faults > 1 ? "s" : ""} found` : "Test done: board passed");
}

async function probe(a, b, c) {
  const ma = TestPlan.boardToMachine(state.board, a, c);
  const mb = TestPlan.boardToMachine(state.board, b, c);
  if (state.mode === "sim") { state.ctl.registerTarget(ma, a.id); state.ctl.registerTarget(mb, b.id); }
  const job = ++state.jobId;
  view.moveProbes(a, b);
  await state.ctl.send({
    msg_type: "run_test", job_id: job, test_type: "digital_high_adc_read",
    arms: [{ arm_id: 0, x: ma.x, y: ma.y }, { arm_id: 1, x: mb.x, y: mb.y }],
    test_params: { tx_arm_id: 0, rx_arm_id: 1 },
  });
  const res = await waitFor((m) => m.msg_type === "test_result" && m.job_id === job, 20000, `job ${job}`);
  if (res.status !== "done") throw new Error(res.error || `Job ${job} failed`);
  const v = res.result.adc_voltage ?? (res.result.adc_raw / 4095) * 3.3;
  return { v, connected: v >= c.threshold, ma, mb };
}

async function runPair(t, c) {
  t.status = "testing";
  t.why = "Probes moving";
  renderResults(t.id);
  view.update(t.id);
  updateSummary(t);

  const r = await probe(t.a, t.b, c);
  t.voltage = r.v;
  t.machine = { a: r.ma, b: r.mb };

  if (t.kind === "continuity") {
    if (r.connected) { t.status = "closed"; t.why = "As designed"; }
    else {
      // open where a track should be: trace whether pad A went to another net instead
      t.why = "Open: tracing where it goes";
      renderResults(t.id);
      const others = state.board.pads
        .filter((p) => p.net !== t.a.net && TestPlan.dist(p, t.a) >= c.minTip)
        .sort((p, q) => TestPlan.dist(p, t.a) - TestPlan.dist(q, t.a))
        .slice(0, 3);
      let found = null;
      for (const p of others) {
        if (state.stopRequested) break;
        const rr = await probe(t.a, p, c);
        if (rr.connected) { found = p; break; }
      }
      if (found) { t.status = "wrong"; t.foundPad = found; t.why = `${t.a.label} goes to ${found.net} (${found.label})`; }
      else { t.status = "broken"; t.why = "Should be closed"; }
    }
  } else {
    if (r.connected) { t.status = "short"; t.why = "Should be open"; }
    else { t.status = "open-ok"; t.why = "As designed"; }
  }
  renderResults(t.id);
  view.update();
  updateSummary();
}

async function stopRun() {
  if (!state.running) return;
  state.stopRequested = true;
  try { await state.ctl.send({ msg_type: "stop" }); } catch {}
}

// ---------------- results / summary ----------------

const PILL = {
  waiting: ["waiting", "Waiting"], testing: ["testing", "Testing"], closed: ["closed", "Closed"],
  "open-ok": ["open-ok", "Open"], broken: ["broken", "Open"], short: ["short", "Short"],
  wrong: ["wrong", "Wrong link"], error: ["error", "Error"],
};

function renderResults(currentId) {
  const box = $("results");
  if (!state.plan) return;
  box.innerHTML = "";
  if (!state.plan.tests.length) { box.innerHTML = '<p class="sub">No pad pairs to test on this board.</p>'; return; }
  for (const t of state.plan.tests) {
    const row = document.createElement("div");
    row.className = "result" + (t.id === currentId ? " current" : "");
    const [cls, label] = PILL[t.status];
    const why = t.why || (t.status === "waiting" ? `Not tested yet · expect ${t.expect}` : "");
    row.innerHTML = `<span class="name"></span><span class="pill ${cls}">${label}</span><span class="why"></span>`;
    row.children[0].textContent = t.name;
    row.children[0].title = `${t.a.label} (${t.a.net}) ↔ ${t.b.label} (${t.b.net}) · ${t.kind}`;
    row.children[2].textContent = why + (t.voltage != null ? ` · ${t.voltage.toFixed(2)} V` : "");
    box.appendChild(row);
    if (t.id === currentId) row.scrollIntoView({ block: "nearest", behavior: "smooth" });
  }
}

function updateSummary(current) {
  const tests = state.plan ? state.plan.tests : [];
  const done = tests.filter((t) => !["waiting", "testing"].includes(t.status)).length;
  $("progressTitle").textContent = `Progress: ${done} of ${tests.length} tested`;
  $("progressBar").style.width = tests.length ? `${(done / tests.length) * 100}%` : "0";

  if (current) {
    const ma = TestPlan.boardToMachine(state.board, current.a, cfg());
    const mb = TestPlan.boardToMachine(state.board, current.b, cfg());
    $("probeText").textContent = `Probe A moving to ${current.a.label}, probe B to ${current.b.label}`;
    $("clampText").textContent = `Arm 0 → (${ma.x}, ${ma.y}) mm · Arm 1 → (${mb.x}, ${mb.y}) mm · Clamp: board held`;
  }

  const counts = { broken: 0, short: 0, wrong: 0 };
  for (const t of tests) if (t.status in counts) counts[t.status]++;
  const total = counts.broken + counts.short + counts.wrong;
  $("faultTitle").textContent = `Faults found: ${total}`;
  const parts = [];
  if (counts.broken) parts.push(`${counts.broken} broken track${counts.broken > 1 ? "s" : ""}`);
  if (counts.short) parts.push(`${counts.short} short${counts.short > 1 ? "s" : ""}`);
  if (counts.wrong) parts.push(`${counts.wrong} wrong link${counts.wrong > 1 ? "s" : ""}`);
  $("faultText").textContent = parts.length ? parts.join(", ") : done ? "None so far" : "No test run yet";
  $("faultSub").textContent = state.mode === "sim" && state.ctl
    ? `Simulated controller · injected: ${(state.ctl.faults || []).join("; ") || "none"}`
    : state.ctl ? "Measured by the ESP32-C6" : "";
}

// ---------------- report export ----------------

function download(name, text, type) {
  const a = document.createElement("a");
  a.href = URL.createObjectURL(new Blob([text], { type }));
  a.download = name;
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 1000);
}

function reportRows() {
  return state.plan.tests.map((t) => ({
    id: t.id, pair: t.name, kind: t.kind, expect: t.expect, result: t.status,
    pad_a: t.a.label, net_a: t.a.net, pad_b: t.b.label, net_b: t.b.net,
    voltage: t.voltage != null ? +t.voltage.toFixed(3) : null, note: t.why || "",
  }));
}

function exportCsv() {
  const rows = reportRows();
  const cols = Object.keys(rows[0]);
  const esc = (v) => (v == null ? "" : /[",\n]/.test(String(v)) ? `"${String(v).replace(/"/g, '""')}"` : String(v));
  download(`${state.board.name}_fpt_report.csv`, [cols.join(","), ...rows.map((r) => cols.map((c) => esc(r[c])).join(","))].join("\n"), "text/csv");
}

function exportJson() {
  const o = state.board.outline;
  download(`${state.board.name}_fpt_report.json`, JSON.stringify({
    board: state.board.fileLabel, size_mm: [+o.width.toFixed(2), +o.height.toFixed(2)],
    controller: state.mode === "sim" ? "simulator" : "esp32-c6-usb",
    started: state.startedAt, finished: state.finishedAt, settings: cfg(), tests: reportRows(),
  }, null, 2), "application/json");
}

// ---------------- wiring ----------------

$("modeUsb").onclick = () => setMode("usb");
$("modeSim").onclick = () => setMode("sim");
$("btnConnect").onclick = connect;
$("btnDisconnect").onclick = disconnect;
$("btnRun").onclick = () => (state.running ? stopRun() : startRun());
$("btnChoose").onclick = () => $("fileInput").click();
$("fileInput").onchange = (e) => { if (e.target.files.length) importFiles(e.target.files); e.target.value = ""; };
$("btnSample").onclick = loadSample;
$("btnCsv").onclick = exportCsv;
$("btnJson").onclick = exportJson;
$("faultMode").onchange = () => { if (state.ctl && state.board && !state.running) { state.ctl.loadBoard(state.board, state.plan, $("faultMode").value); updateSummary(); } };
for (const id of ["minTip"]) $(id).onchange = () => { if (!state.running) replan(); };

const drop = $("drop");
drop.addEventListener("dragover", (e) => { e.preventDefault(); drop.classList.add("over"); });
drop.addEventListener("dragleave", () => drop.classList.remove("over"));
drop.addEventListener("drop", (e) => { e.preventDefault(); drop.classList.remove("over"); if (e.dataTransfer.files.length) importFiles(e.dataTransfer.files); });

setMode(Controllers.SerialController.supported() ? "usb" : "sim");
log("sys", "Dashboard ready. Connect the controller and import a board.");
