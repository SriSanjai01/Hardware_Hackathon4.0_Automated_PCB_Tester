// Board drawing: outline, pads, test-pair links coloured by result, the two probes and the clamp jaws.
// Everything is drawn in board millimetres (KiCad axes) inside one SVG viewBox.

"use strict";

const SVGNS = "http://www.w3.org/2000/svg";
const el = (tag, attrs = {}, parent) => {
  const e = document.createElementNS(SVGNS, tag);
  for (const [k, v] of Object.entries(attrs)) e.setAttribute(k, v);
  if (parent) parent.appendChild(e);
  return e;
};

const LINE_STYLE = {
  closed:  { stroke: "var(--green)",  dash: null },
  "open-ok": { stroke: "var(--grey)", dash: "0.45 0.35" },
  broken:  { stroke: "var(--red)",    dash: "1 0.5" },
  short:   { stroke: "var(--orange)", dash: null },
  wrong:   { stroke: "var(--purple)", dash: "0.9 0.3 0.3 0.3" },
  testing: { stroke: "var(--blue)",   dash: "0.5 0.3" },
  error:   { stroke: "#3d4257",       dash: "0.3 0.3" },
};

class BoardView {
  constructor(wrap) {
    this.wrap = wrap;
    this.svg = null;
  }

  load(board, plan) {
    this.board = board;
    this.plan = plan;
    const o = board.outline;
    this.m = { left: 14, top: 7, right: 6, bottom: 6 };
    const vb = [o.minX - this.m.left, o.minY - this.m.top, o.width + this.m.left + this.m.right, o.height + this.m.top + this.m.bottom];
    this.wrap.innerHTML = "";
    const svg = el("svg", { id: "boardSvg", viewBox: vb.join(" "), role: "img", "aria-label": `Board ${board.name}` }, this.wrap);
    this.svg = svg;

    // outline: chain the Edge.Cuts segments into one filled path where possible
    el("path", { d: this._outlinePath(o.segments), fill: "var(--board)", stroke: "#123d2e", "stroke-width": 0.25, "fill-rule": "evenodd", "stroke-linejoin": "round" }, svg);

    // dimensions
    const dim = el("g", { class: "dim" }, svg);
    const yTop = o.minY - 4.2;
    el("line", { x1: o.minX - 1, y1: yTop, x2: o.maxX + 1, y2: yTop, stroke: "#5b6080", "stroke-width": 0.18 }, dim);
    el("text", { x: (o.minX + o.maxX) / 2, y: yTop - 0.8, "text-anchor": "middle" }, dim).textContent = `${o.width.toFixed(1)} mm`;
    const xLeft = o.minX - 2.5;
    el("line", { x1: xLeft, y1: o.minY, x2: xLeft, y2: o.maxY, stroke: "#5b6080", "stroke-width": 0.18 }, dim);
    const tv = el("text", { x: xLeft - 1.2, y: (o.minY + o.maxY) / 2, "text-anchor": "end", "dominant-baseline": "middle" }, dim);
    tv.textContent = `${o.height.toFixed(1)} mm`;
    if (o.guessed) el("text", { x: o.minX, y: o.maxY + 3.5 }, dim).textContent = "No Edge.Cuts in file: size taken from pad spread";

    // pads
    const padR = Math.max(0.45, Math.min(0.75, Math.min(o.width, o.height) / 50));
    this.padR = padR;
    const pads = el("g", {}, svg);
    for (const p of board.pads) el("circle", { cx: p.x, cy: p.y, r: padR, fill: "var(--pad)" }, pads);

    // clamp jaws (two L-shaped jaws on the diagonal)
    this.jaws = el("g", {}, svg);
    const jawLen = Math.min(10, Math.min(o.width, o.height) * 0.45), t = 0.9;
    const tl = el("path", { class: "jaw", d: `M${o.minX - t} ${o.minY + jawLen} V${o.minY - t} H${o.minX + jawLen} V${o.minY} H${o.minX} V${o.minY + jawLen} Z`, fill: "#f2a65a", stroke: "#b86b1f", "stroke-width": 0.15 }, this.jaws);
    const br = el("path", { class: "jaw", d: `M${o.maxX + t} ${o.maxY - jawLen} V${o.maxY + t} H${o.maxX - jawLen} V${o.maxY} H${o.maxX} V${o.maxY - jawLen} Z`, fill: "#f2a65a", stroke: "#b86b1f", "stroke-width": 0.15 }, this.jaws);
    this.jawEls = [tl, br];
    this.setClamp("open");

    this.linesG = el("g", {}, svg);
    this.labelsG = el("g", {}, svg);
    this.ringsG = el("g", {}, svg);

    // probes
    this.probes = [0, 1].map((i) => {
      const g = el("g", { class: "probe" }, svg);
      el("circle", { r: 1.5, fill: "rgba(58,123,234,0.12)", stroke: "var(--blue)", "stroke-width": 0.28 }, g);
      el("circle", { r: 0.25, fill: "var(--blue)" }, g);
      const tx = el("text", { y: -1.9, "text-anchor": "middle", "font-size": 1.3, "font-weight": 800, fill: "var(--blue)" }, g);
      tx.textContent = i === 0 ? "A" : "B";
      return g;
    });
    this.parkProbes();
    this.drawLabels();
    this.update();
  }

  _outlinePath(segs) {
    // join segments end-to-end into closed loops
    const key = (p) => `${p.x.toFixed(3)},${p.y.toFixed(3)}`;
    const left = segs.slice();
    let d = "";
    while (left.length) {
      let s = left.shift();
      const start = s.a;
      d += `M${s.a.x} ${s.a.y} L${s.b.x} ${s.b.y} `;
      let cur = s.b;
      for (let guard = 0; guard < 10000 && left.length; guard++) {
        const i = left.findIndex((q) => key(q.a) === key(cur) || key(q.b) === key(cur));
        if (i < 0) break;
        const q = left.splice(i, 1)[0];
        const next = key(q.a) === key(cur) ? q.b : q.a;
        d += `L${next.x} ${next.y} `;
        cur = next;
        if (key(cur) === key(start)) break;
      }
      d += "Z ";
    }
    return d;
  }

  drawLabels() {
    this.labelsG.innerHTML = "";
    const used = new Map();
    for (const t of this.plan.tests) { used.set(t.a.id, t.a); used.set(t.b.id, t.b); }
    for (const p of used.values()) {
      const g = el("g", { class: "tp-label" }, this.labelsG);
      const w = 0.72 * p.label.length + 0.9;
      const y = p.y + this.padR + 1.25;
      el("rect", { x: p.x - w / 2, y: y - 0.85, width: w, height: 1.6, rx: 0.8, stroke: "rgba(0,0,0,0.15)", "stroke-width": 0.06 }, g);
      el("text", { x: p.x, y: y, "text-anchor": "middle", "dominant-baseline": "middle" }, g).textContent = p.label;
      el("circle", { cx: p.x, cy: p.y, r: this.padR * 0.95, fill: "#fff3d6", stroke: "#c48a1e", "stroke-width": 0.12 }, this.labelsG);
    }
  }

  _curve(a, b, i) {
    const mx = (a.x + b.x) / 2, my = (a.y + b.y) / 2;
    const dx = b.x - a.x, dy = b.y - a.y;
    const len = Math.hypot(dx, dy) || 1;
    const bend = (i % 2 ? 1 : -1) * Math.min(4, len * 0.08);
    return `M${a.x} ${a.y} Q${mx - (dy / len) * bend} ${my + (dx / len) * bend} ${b.x} ${b.y}`;
  }

  update(currentId) {
    this.linesG.innerHTML = "";
    this.ringsG.innerHTML = "";
    this.plan.tests.forEach((t, i) => {
      const st = LINE_STYLE[t.status];
      const d = this._curve(t.a, t.b, i);
      if (!st) {
        // waiting: faint guide
        el("path", { d, fill: "none", stroke: "rgba(255,255,255,0.28)", "stroke-width": 0.18, "stroke-dasharray": "0.4 0.4" }, this.linesG);
        return;
      }
      el("path", { d, fill: "none", stroke: "#fff", "stroke-width": 0.62, "stroke-linecap": "round", opacity: 0.9 }, this.linesG);
      const line = el("path", { d, fill: "none", stroke: st.stroke, "stroke-width": 0.4, "stroke-linecap": st.dash ? "butt" : "round" }, this.linesG);
      if (st.dash) line.setAttribute("stroke-dasharray", st.dash);
      if (t.status === "testing") line.setAttribute("class", "testing-line");
      if (t.status === "wrong" && t.foundPad) {
        el("path", { d: `M${t.a.x} ${t.a.y} L${t.foundPad.x} ${t.foundPad.y}`, fill: "none", stroke: "var(--purple)", "stroke-width": 0.22, "stroke-dasharray": "0.3 0.3", opacity: 0.8 }, this.linesG);
      }
    });
    const cur = this.plan.tests.find((t) => t.id === currentId);
    if (cur) for (const p of [cur.a, cur.b]) el("circle", { cx: p.x, cy: p.y, r: 1.5, fill: "none", stroke: "var(--blue)", "stroke-width": 0.3 }, this.ringsG);
  }

  moveProbes(a, b) {
    this.probes[0].style.transform = `translate(${a.x}px, ${a.y}px)`;
    this.probes[1].style.transform = `translate(${b.x}px, ${b.y}px)`;
  }

  parkProbes() {
    const o = this.board.outline;
    this.moveProbes({ x: o.minX - 5, y: o.maxY + 2 }, { x: o.maxX + 3.5, y: o.maxY + 2 });
  }

  setClamp(state) {
    if (!this.jawEls) return;
    const gap = state === "firm" ? 0 : state === "closing" ? 1.2 : 3.5;
    this.jawEls[0].style.transform = `translate(${-gap}px, ${-gap}px)`;
    this.jawEls[1].style.transform = `translate(${gap}px, ${gap}px)`;
  }
}

window.BoardView = BoardView;
