// Link to the ESP32-C6: newline-delimited JSON over USB serial (Web Serial API),
// plus a simulator that speaks the same protocol so the dashboard runs without hardware.
//
// Host -> ESP32                                       ESP32 -> Host
// {"msg_type":"hello"}                                {"msg_type":"hello","fw":"...","board":"ESP32-C6"}
// {"msg_type":"clamp","action":"close"|"open"}        {"msg_type":"clamp_status","state":"closing"|"firm"|"not_firm"|"open"}
// {"msg_type":"run_test","job_id":N,...}              {"msg_type":"probe_status","job_id":N,"state":"moving"|"lowered"|"raised"}
//                                                     {"msg_type":"test_result","job_id":N,"status":"done"|"error",
//                                                      "result":{"adc_raw":R,"adc_voltage":V},"error":"..."}
// {"msg_type":"stop"}                                 {"msg_type":"stopped"}

"use strict";

// Text for the on-screen log: never show a Wi-Fi password
const logText = (msg) => JSON.stringify(msg, (k, v) => (k === "pass" ? "********" : v));

class SerialController extends EventTarget {
  constructor() {
    super();
    this.port = null;
    this.reader = null;
    this.writer = null;
    this.kind = "usb";
  }

  static supported() { return "serial" in navigator; }

  async connect(baudRate = 115200) {
    // filter for Espressif's built-in USB-Serial/JTAG (VID 0x303A); the user can still pick any port
    this.port = await navigator.serial.requestPort({ filters: [{ usbVendorId: 0x303a }] }).catch(() => navigator.serial.requestPort());
    await this.port.open({ baudRate });
    const enc = new TextEncoderStream();
    enc.readable.pipeTo(this.port.writable);
    this.writer = enc.writable.getWriter();
    this._readLoop();
    this.send({ msg_type: "hello" });
    const info = this.port.getInfo();
    return `USB ${info.usbVendorId ? "0x" + info.usbVendorId.toString(16) : "serial"}`;
  }

  async _readLoop() {
    const dec = new TextDecoderStream();
    this.port.readable.pipeTo(dec.writable).catch(() => {});
    this.reader = dec.readable.getReader();
    let buf = "";
    try {
      for (;;) {
        const { value, done } = await this.reader.read();
        if (done) break;
        buf += value;
        let nl;
        while ((nl = buf.indexOf("\n")) >= 0) {
          const line = buf.slice(0, nl).trim();
          buf = buf.slice(nl + 1);
          if (!line) continue;
          try { this._emit(JSON.parse(line)); }
          catch { this.dispatchEvent(new CustomEvent("log", { detail: { dir: "in", text: line } })); } // firmware debug print
        }
      }
    } catch (e) {
      this.dispatchEvent(new CustomEvent("disconnect", { detail: String(e) }));
    }
  }

  _emit(msg) {
    this.dispatchEvent(new CustomEvent("log", { detail: { dir: "in", text: JSON.stringify(msg) } }));
    this.dispatchEvent(new CustomEvent("message", { detail: msg }));
  }

  async send(msg) {
    this.dispatchEvent(new CustomEvent("log", { detail: { dir: "out", text: logText(msg) } }));
    await this.writer.write(JSON.stringify(msg) + "\n");
  }

  async disconnect() {
    try { await this.reader?.cancel(); } catch {}
    try { await this.writer?.close(); } catch {}
    try { await this.port?.close(); } catch {}
  }
}

// ---------------- simulator ----------------
// Knows the board's real (possibly faulty) connectivity and answers like the firmware would,
// including travel time for the arms and a little ADC noise.

class SimulatedController extends EventTarget {
  constructor() {
    super();
    this.kind = "sim";
    this.truth = null;      // pad id -> actual net id
    this.lastPos = [{ x: -40, y: 140 }, { x: 40, y: 140 }];
    this.stopped = false;
    this.faults = [];
  }

  async connect() {
    setTimeout(() => this._reply({ msg_type: "hello", fw: "openfpt-sim 0.1", board: "ESP32-C6 (simulated)" }), 250);
    return "Simulator";
  }

  // Build actual connectivity from the design, then inject faults.
  loadBoard(board, plan, mode) {
    this.truth = new Map(board.pads.map((p) => [p.id, p.net]));
    this.byMachine = new Map(); // "x,y" -> pad id, filled by the app for the coordinates it will send
    this.faults = [];
    if (mode === "none") return;

    const tests = plan.tests;
    const cont = tests.filter((t) => t.kind === "continuity");
    const iso = tests.filter((t) => t.kind === "isolation");
    const pick = (arr, k) => arr.slice().sort(() => Math.random() - 0.5).slice(0, k);

    let open, short, wrong;
    if (mode === "demo") {
      // fixed faults for the sample board, matching the bench mock-up
      const byName = (n) => tests.find((t) => t.name === n);
      open = byName("TP5 to TP6");
      short = byName("TP7 to TP8") || byName("TP3 to TP7");
      wrong = byName("TP11 to TP12");
    }
    open = open || pick(cont, 1)[0];
    short = short || pick(iso, 1)[0];
    wrong = wrong || pick(cont.filter((t) => t !== open), 1)[0];

    if (open) { this.truth.set(open.b.id, `__broken_${open.b.id}`); this.faults.push(`broken track at ${open.b.label}`); }
    if (short) {
      const netA = this.truth.get(short.a.id), netB = this.truth.get(short.b.id);
      for (const [k, v] of this.truth) if (v === netB) this.truth.set(k, netA);
      this.faults.push(`short between ${short.a.label} and ${short.b.label}`);
    }
    if (wrong) {
      // the track from wrong.a was routed to the nearest pad of another net
      const others = board.pads.filter((p) => this.truth.get(p.id) !== this.truth.get(wrong.a.id));
      others.sort((p, q) => TestPlan.dist(p, wrong.a) - TestPlan.dist(q, wrong.a));
      if (others[0]) { this.truth.set(wrong.a.id, this.truth.get(others[0].id)); this.faults.push(`${wrong.a.label} linked to ${others[0].net}`); }
    }
  }

  registerTarget(machine, padId) { this.byMachine.set(`${machine.x},${machine.y}`, padId); }

  _reply(msg, delay = 0) {
    setTimeout(() => {
      if (this.stopped && msg.msg_type !== "stopped" && msg.msg_type !== "clamp_status") return;
      this.dispatchEvent(new CustomEvent("log", { detail: { dir: "in", text: JSON.stringify(msg) } }));
      this.dispatchEvent(new CustomEvent("message", { detail: msg }));
    }, delay);
  }

  async send(msg) {
    this.dispatchEvent(new CustomEvent("log", { detail: { dir: "out", text: logText(msg) } }));
    if (msg.msg_type === "stop") { this.stopped = true; this._reply({ msg_type: "stopped" }, 100); return; }
    if (msg.msg_type === "clamp") {
      this.stopped = false;
      if (msg.action === "close") {
        this._reply({ msg_type: "clamp_status", state: "closing" }, 50);
        this._reply({ msg_type: "clamp_status", state: "firm", current_ma: 612 }, 1400);
      } else {
        this._reply({ msg_type: "clamp_status", state: "opening" }, 50);
        this._reply({ msg_type: "clamp_status", state: "open" }, 900);
      }
      return;
    }
    if (msg.msg_type === "run_test") {
      const [a0, a1] = msg.arms;
      const travel = Math.max(TestPlan.dist(a0, this.lastPos[0]), TestPlan.dist(a1, this.lastPos[1]));
      this.lastPos = [a0, a1];
      const tMove = 350 + travel * 18;  // servo slew
      const tLower = tMove + 300;
      const tRead = tLower + 350;
      this._reply({ msg_type: "probe_status", job_id: msg.job_id, state: "moving" }, 20);
      this._reply({ msg_type: "probe_status", job_id: msg.job_id, state: "lowered" }, tLower);
      const padA = this.byMachine.get(`${a0.x},${a0.y}`), padB = this.byMachine.get(`${a1.x},${a1.y}`);
      const connected = padA && padB && this.truth.get(padA) === this.truth.get(padB);
      const v = connected ? 3.18 + (Math.random() - 0.5) * 0.08 : 0.03 + Math.random() * 0.05;
      this._reply({
        msg_type: "test_result", job_id: msg.job_id, status: "done",
        result: { adc_raw: Math.round((v / 3.3) * 4095), adc_voltage: +v.toFixed(3) },
      }, tRead);
      this._reply({ msg_type: "probe_status", job_id: msg.job_id, state: "raised" }, tRead + 150);
      return;
    }
    if (msg.msg_type === "wifi_set") {
      this.ssid = msg.ssid;
      this._reply({ msg_type: "wifi_status", state: "connecting", ssid: msg.ssid }, 50);
      this._reply({ msg_type: "wifi_status", state: "connected", ssid: msg.ssid, ip: "192.168.1.50", rssi: -52 }, 1500);
      return;
    }
    if (msg.msg_type === "wifi_clear") this.ssid = "";
    if (msg.msg_type === "wifi_clear" || msg.msg_type === "wifi_get") {
      this._reply(this.ssid ? { msg_type: "wifi_status", state: "connected", ssid: this.ssid, ip: "192.168.1.50" } : { msg_type: "wifi_status", state: "off", ssid: "" }, 50);
      return;
    }
    if (msg.msg_type === "hello") this._reply({ msg_type: "hello", fw: "openfpt-sim 0.1", board: "ESP32-C6 (simulated)" }, 100);
  }

  async disconnect() {}
}

window.Controllers = { SerialController, SimulatedController };
