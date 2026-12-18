// Board import: turns KiCad .kicad_pcb, or a Gerber Edge_Cuts file plus an
// IPC-D-356 netlist, into one board model:
//   { name, outline: {minX,minY,maxX,maxY,width,height,segments}, pads: [...], nets: [...] }
// Each pad: { id, ref, pin, label, net, x, y, isTestPoint }  (board mm, KiCad axes: y down)

"use strict";

// ---------- S-expression reader (for .kicad_pcb) ----------

function parseSexpr(text) {
  let i = 0;
  const n = text.length;
  function skip() {
    while (i < n) {
      const c = text[i];
      if (c === " " || c === "\n" || c === "\r" || c === "\t") i++;
      else break;
    }
  }
  function atom() {
    if (text[i] === '"') {
      i++;
      let s = "";
      while (i < n && text[i] !== '"') {
        if (text[i] === "\\" && i + 1 < n) { s += text[i + 1]; i += 2; }
        else s += text[i++];
      }
      i++;
      return s;
    }
    const start = i;
    while (i < n && !" \n\r\t()".includes(text[i])) i++;
    return text.slice(start, i);
  }
  function list() {
    i++; // (
    const out = [];
    for (;;) {
      skip();
      if (i >= n) throw new Error("Unexpected end of file while reading the PCB");
      if (text[i] === ")") { i++; return out; }
      out.push(text[i] === "(" ? list() : atom());
    }
  }
  skip();
  if (text[i] !== "(") throw new Error("This does not look like a KiCad file");
  return list();
}

const isList = (v) => Array.isArray(v);
const head = (v) => (isList(v) ? v[0] : null);
const child = (node, name) => node.find((c) => head(c) === name);
const children = (node, name) => node.filter((c) => head(c) === name);
const num = (v) => parseFloat(v);

function rotate(x, y, deg) {
  // KiCad rotation is counter-clockwise on screen with y pointing down
  const r = (-deg * Math.PI) / 180;
  return { x: x * Math.cos(r) - y * Math.sin(r), y: x * Math.sin(r) + y * Math.cos(r) };
}

function outlineFromSegments(segments) {
  if (!segments.length) return null;
  let minX = Infinity, minY = Infinity, maxX = -Infinity, maxY = -Infinity;
  for (const s of segments) {
    for (const p of [s.a, s.b, ...(s.extra || [])]) {
      minX = Math.min(minX, p.x); maxX = Math.max(maxX, p.x);
      minY = Math.min(minY, p.y); maxY = Math.max(maxY, p.y);
    }
  }
  return { minX, minY, maxX, maxY, width: maxX - minX, height: maxY - minY, segments };
}

function arcPoints(start, mid, end) {
  // sample an arc through three points (for outline drawing and bounds)
  const ax = start.x, ay = start.y, bx = mid.x, by = mid.y, cx = end.x, cy = end.y;
  const d = 2 * (ax * (by - cy) + bx * (cy - ay) + cx * (ay - by));
  if (Math.abs(d) < 1e-9) return [start, end];
  const ux = ((ax * ax + ay * ay) * (by - cy) + (bx * bx + by * by) * (cy - ay) + (cx * cx + cy * cy) * (ay - by)) / d;
  const uy = ((ax * ax + ay * ay) * (cx - bx) + (bx * bx + by * by) * (ax - cx) + (cx * cx + cy * cy) * (bx - ax)) / d;
  const r = Math.hypot(ax - ux, ay - uy);
  let a0 = Math.atan2(ay - uy, ax - ux), a1 = Math.atan2(by - uy, bx - ux), a2 = Math.atan2(cy - uy, cx - ux);
  const norm = (a) => ((a % (2 * Math.PI)) + 2 * Math.PI) % (2 * Math.PI);
  let ccw = norm(a1 - a0) < norm(a2 - a0);
  let sweep = ccw ? norm(a2 - a0) : -norm(a0 - a2);
  const pts = [];
  const steps = 16;
  for (let k = 0; k <= steps; k++) {
    const a = a0 + (sweep * k) / steps;
    pts.push({ x: ux + r * Math.cos(a), y: uy + r * Math.sin(a) });
  }
  return pts;
}

function edgeSegmentsFrom(node, transform) {
  // gr_line / gr_rect / gr_arc / gr_circle / gr_poly (and fp_* inside footprints) on Edge.Cuts
  const segs = [];
  const t = transform || ((p) => p);
  for (const g of node) {
    if (!isList(g)) continue;
    const kind = head(g);
    if (!/^(gr|fp)_(line|rect|arc|circle|poly)$/.test(kind)) continue;
    const layer = child(g, "layer");
    if (!layer || layer[1] !== "Edge.Cuts") continue;
    const pt = (name) => { const c = child(g, name); return c ? t({ x: num(c[1]), y: num(c[2]) }) : null; };
    const shape = kind.slice(3);
    if (shape === "line") segs.push({ a: pt("start"), b: pt("end") });
    else if (shape === "rect") {
      const s = pt("start"), e = pt("end");
      const c2 = { x: e.x, y: s.y }, c4 = { x: s.x, y: e.y };
      segs.push({ a: s, b: c2 }, { a: c2, b: e }, { a: e, b: c4 }, { a: c4, b: s });
    } else if (shape === "arc") {
      const s = pt("start"), m = pt("mid"), e = pt("end");
      if (m) {
        const pts = arcPoints(s, m, e);
        for (let k = 0; k < pts.length - 1; k++) segs.push({ a: pts[k], b: pts[k + 1] });
      } else if (s && e) segs.push({ a: s, b: e });
    } else if (shape === "circle") {
      const c = pt("center"), e = pt("end");
      const r = Math.hypot(e.x - c.x, e.y - c.y);
      for (let k = 0; k < 24; k++) {
        const a0 = (k / 24) * 2 * Math.PI, a1 = ((k + 1) / 24) * 2 * Math.PI;
        segs.push({ a: { x: c.x + r * Math.cos(a0), y: c.y + r * Math.sin(a0) }, b: { x: c.x + r * Math.cos(a1), y: c.y + r * Math.sin(a1) } });
      }
    } else if (shape === "poly") {
      const ptsNode = child(g, "pts");
      const pts = ptsNode ? children(ptsNode, "xy").map((p) => t({ x: num(p[1]), y: num(p[2]) })) : [];
      for (let k = 0; k < pts.length; k++) segs.push({ a: pts[k], b: pts[(k + 1) % pts.length] });
    }
  }
  return segs;
}

function parseKicadPcb(text, fileName) {
  const root = parseSexpr(text);
  if (head(root) !== "kicad_pcb") throw new Error("Not a .kicad_pcb file");

  // net table (KiCad 5–8: (net 1 "GND"); KiCad 9 may omit numbers and use names directly)
  const netNames = {};
  for (const n of children(root, "net")) netNames[n[1]] = n[2] !== undefined ? n[2] : n[1];

  const segments = edgeSegmentsFrom(root);
  const pads = [];

  for (const fp of children(root, "footprint").concat(children(root, "module"))) {
    const at = child(fp, "at") || ["at", 0, 0, 0];
    const fx = num(at[1]), fy = num(at[2]), frot = num(at[3] || 0);
    const toBoard = (p) => { const r = rotate(p.x, p.y, frot); return { x: fx + r.x, y: fy + r.y }; };

    // reference designator: KiCad 8+ (property "Reference" "R1"), older (fp_text reference "R1")
    let ref = "";
    const prop = children(fp, "property").find((p) => p[1] === "Reference");
    if (prop) ref = prop[2];
    else {
      const t = children(fp, "fp_text").find((p) => p[1] === "reference");
      if (t) ref = t[2];
    }

    segments.push(...edgeSegmentsFrom(fp, toBoard));

    for (const pad of children(fp, "pad")) {
      const pin = pad[1];
      const pat = child(pad, "at");
      if (!pat) continue;
      const netNode = child(pad, "net");
      if (!netNode) continue; // unconnected pad: nothing to test
      const net = netNode.length > 2 ? netNode[2] : netNames[netNode[1]] || netNode[1];
      if (!net || net.startsWith("unconnected-")) continue;
      const pos = toBoard({ x: num(pat[1]), y: num(pat[2]) });
      pads.push({ ref, pin, net, x: pos.x, y: pos.y });
    }
  }

  return finishBoard(fileName.replace(/\.kicad_pcb$/i, ""), fileName, outlineFromSegments(segments), pads);
}

// ---------- Gerber Edge_Cuts (outline only) ----------

function parseGerberOutline(text) {
  let intDigits = 4, decDigits = 6, unitScale = 1;
  const fs = text.match(/%FS[LT]?A?X(\d)(\d)Y(\d)(\d)\*%/);
  if (fs) { intDigits = +fs[1]; decDigits = +fs[2]; }
  if (/%MOIN\*%/.test(text)) unitScale = 25.4;
  const toMM = (s) => (parseInt(s, 10) / Math.pow(10, decDigits)) * unitScale;
  let x = 0, y = 0, interp = "G01";
  const segs = [];
  for (const raw of text.split("*")) {
    const cmd = raw.replace(/\s+/g, "");
    if (!cmd || cmd.startsWith("%")) continue;
    const g = cmd.match(/G0?([123])/);
    if (g) interp = "G0" + g[1];
    const mx = cmd.match(/X(-?\d+)/), my = cmd.match(/Y(-?\d+)/);
    const d = cmd.match(/D0?([123])$/);
    if (!mx && !my && !d) continue;
    const nx = mx ? toMM(mx[1]) : x, ny = my ? -toMM(my[1]) : y; // Gerber y is up; flip to KiCad's y-down
    if (d && d[1] === "1") segs.push({ a: { x, y }, b: { x: nx, y: ny } });
    x = nx; y = ny;
  }
  void intDigits; void interp;
  return outlineFromSegments(segs);
}

// ---------- IPC-D-356 netlist (pads + nets, exported by KiCad with the Gerbers) ----------

function parseIpc356(text) {
  let metric = false;
  if (/^P\s+UNITS\s+CUST\s*1/m.test(text) || /^P\s+UNITS\s+SI/m.test(text)) metric = true;
  const pads = [];
  for (const line of text.split(/\r?\n/)) {
    if (!/^3[12]7/.test(line)) continue; // 317 = through-hole, 327 = SMD test access
    const net = line.substring(3, 17).trim();
    const ref = line.substring(20, 26).trim();
    const pin = line.substring(27, 31).trim();
    const m = line.match(/X([+-]?\d+)Y([+-]?\d+)/);
    if (!m || !net || net === "N/C") continue;
    const scale = metric ? 0.001 : 0.0001 * 25.4;
    pads.push({ ref, pin, net: net.replace(/^\//, ""), x: parseInt(m[1], 10) * scale, y: -parseInt(m[2], 10) * scale });
  }
  return pads;
}

// ---------- common ----------

function finishBoard(name, fileLabel, outline, rawPads) {
  // keep one pad per ref+pin, label test points TPn by their reference
  const seen = new Set();
  const pads = [];
  for (const p of rawPads) {
    const key = `${p.ref}.${p.pin}`;
    if (seen.has(key)) continue;
    seen.add(key);
    const isTestPoint = /^TP\d+/i.test(p.ref);
    pads.push({ ...p, id: key, isTestPoint, label: isTestPoint ? p.ref : `${p.ref}.${p.pin}` });
  }

  if (!outline && pads.length) {
    // no Edge.Cuts: fall back to pad bounds with a 2 mm margin
    const xs = pads.map((p) => p.x), ys = pads.map((p) => p.y);
    outline = outlineFromSegments([{ a: { x: Math.min(...xs) - 2, y: Math.min(...ys) - 2 }, b: { x: Math.max(...xs) + 2, y: Math.max(...ys) + 2 } }]);
    outline.guessed = true;
  }
  if (!outline) throw new Error("No board outline (Edge.Cuts) and no pads found");

  const nets = [...new Set(pads.map((p) => p.net))].sort();
  return { name, fileLabel, outline, pads, nets };
}

async function importBoardFiles(fileList) {
  const files = [...fileList];
  const pcb = files.find((f) => /\.kicad_pcb$/i.test(f.name));
  if (pcb) return parseKicadPcb(await pcb.text(), pcb.name);

  const ipc = files.find((f) => /\.(ipc|d356|356)$/i.test(f.name));
  const edge = files.find((f) => /(edge_cuts|\.gm1$|\.gko$)/i.test(f.name));
  if (!ipc && !edge) {
    throw new Error("Drop a .kicad_pcb file, or the Gerber Edge_Cuts file together with the IPC-D-356 netlist (.ipc / .d356)");
  }
  const outline = edge ? parseGerberOutline(await edge.text()) : null;
  const pads = ipc ? parseIpc356(await ipc.text()) : [];
  if (!pads.length) throw new Error("Board outline read, but no netlist: also drop the IPC-D-356 netlist (KiCad: File → Fabrication Outputs → IPC-D-356)");
  const base = (ipc || edge).name.replace(/(-Edge_Cuts)?\.[^.]+$/i, "");
  return finishBoard(base, `${base} (Gerber + IPC-356)`, outline, pads);
}

window.BoardImport = { importBoardFiles, parseKicadPcb, parseGerberOutline, parseIpc356 };
