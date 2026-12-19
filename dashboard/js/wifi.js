// Wi-Fi card: send credentials to the board over USB, or write them into an Arduino sketch.
// The password is only held in the input box: it is never stored, logged or sent online.

"use strict";

const SketchWifi = (() => {
  const cString = (s) => `"${s.replace(/\\/g, "\\\\").replace(/"/g, '\\"')}"`;

  // Matches  #define NAME "x"  and  const char* NAME = "x"  (also char NAME[], String NAME), not comments
  const pattern = (name) => new RegExp(
    `^([ \\t]*(?:#define[ \\t]+${name}[ \\t]+|[\\w \\t*:]*\\b${name}[ \\t]*(?:\\[[^\\]\\n]*\\])?[ \\t]*=[ \\t]*))"(?:[^"\\\\\\n]|\\\\.)*"`, "gm");

  function apply(source, ssid, pass) {
    const missing = [];
    let text = source;
    for (const [label, name, value] of [["WIFI_SSID", "WIFI_SSID", ssid], ["WIFI_PASS", "WIFI_PASS(?:WORD)?", pass]]) {
      let found = 0;
      text = text.replace(pattern(name), (_, before) => { found++; return before + cString(value); });
      if (!found) missing.push(label);
    }
    return { text, missing };
  }
  return { apply };
})();

if (typeof module !== "undefined") module.exports = SketchWifi;
else (() => {
  let replyTimer = null;

  function setStatus(text, level) {
    const box = $("wifiStatus");
    box.textContent = text;
    box.classList.toggle("warnline", level === "bad");
  }

  function credentials() {
    const ssid = $("wifiSsid").value, pass = $("wifiPass").value;
    const bytes = (s) => new TextEncoder().encode(s).length;
    if (!ssid) return toast("Enter the Wi-Fi name");
    if (bytes(ssid) > 32) return toast("The Wi-Fi name is too long (32 characters at most)");
    if (pass && (bytes(pass) < 8 || bytes(pass) > 64)) return toast("The password must be 8 to 64 characters, or empty for an open network");
    return { ssid, pass };
  }

  async function sendToBoard(msg) {
    if (!state.ctl) return toast("Connect the controller first (step 1)");
    if (state.running) return toast("Wait for the test to finish first");
    setStatus("Sending to the board…");
    clearTimeout(replyTimer);
    replyTimer = setTimeout(() => setStatus("No reply. Upload the latest flying_probe firmware, then try again", "bad"), 4000);
    try { await state.ctl.send(msg); }
    catch (e) { clearTimeout(replyTimer); setStatus(`Could not send: ${e.message || e}`, "bad"); }
  }

  function onMessage(msg) {
    if (msg.msg_type === "error" && /^wifi_/.test(msg.cmd || "")) {
      clearTimeout(replyTimer);
      setStatus(msg.error === "unknown msg_type" ? "This firmware has no Wi-Fi support: upload the latest flying_probe" : msg.error, "bad");
      return;
    }
    if (msg.msg_type !== "wifi_status") return;
    clearTimeout(replyTimer);
    const sim = state.mode === "sim" ? " (simulated)" : "";
    const text = {
      off: "No Wi-Fi saved on the board",
      connecting: `Saved. Joining ${msg.ssid}…`,
      connected: `Connected to ${msg.ssid}, address ${msg.ip}${sim}`,
      failed: `Could not join ${msg.ssid}: ${msg.reason || "no connection"}`,
    }[msg.state] || msg.state;
    setStatus(text, msg.state === "failed" ? "bad" : "");
    if (msg.state === "connected") $("wifiPass").value = "";
  }

  async function updateSketch(file, handle) {
    const c = credentials();
    if (!c) return;
    const { text, missing } = SketchWifi.apply(await file.text(), c.ssid, c.pass);
    if (missing.length) {
      setStatus(`${file.name} was not changed: no ${missing.join(" or ")} = "…" line found`, "bad");
      return;
    }
    if (handle) {
      const out = await handle.createWritable();
      await out.write(text);
      await out.close();
      setStatus(`Updated ${file.name}. Now click Upload in Arduino IDE`);
    } else {
      download(file.name, text, "text/plain");
      setStatus(`Downloaded an updated ${file.name}. Open that copy in Arduino IDE and upload it`);
    }
  }

  async function chooseSketch() {
    if (!credentials()) return;
    if (!window.showOpenFilePicker) return $("sketchInput").click();
    try {
      const [handle] = await window.showOpenFilePicker({ types: [{ description: "Arduino sketch", accept: { "text/plain": [".ino", ".h", ".cpp"] } }] });
      await updateSketch(await handle.getFile(), handle);
    } catch (e) {
      if (e.name !== "AbortError") setStatus(`Could not update the sketch: ${e.message}`, "bad");
    }
  }

  $("btnWifiSend").onclick = () => { const c = credentials(); if (c) sendToBoard({ msg_type: "wifi_set", ssid: c.ssid, pass: c.pass }); };
  $("btnWifiForget").onclick = () => sendToBoard({ msg_type: "wifi_clear" });
  $("btnWifiShow").onclick = () => {
    const show = $("wifiPass").type === "password";
    $("wifiPass").type = show ? "text" : "password";
    $("btnWifiShow").textContent = show ? "Hide" : "Show";
  };
  $("btnSketch").onclick = chooseSketch;
  $("sketchInput").onchange = async (e) => { const f = e.target.files[0]; e.target.value = ""; if (f) await updateSketch(f, null); };

  window.WifiCard = { onMessage, reset: () => { clearTimeout(replyTimer); setStatus("Connect the controller to check"); } };
})();
