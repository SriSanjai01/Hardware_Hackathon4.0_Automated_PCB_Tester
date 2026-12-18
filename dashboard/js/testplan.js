// Test plan: which pad pairs to probe, and what result the design expects.
//   continuity: two pads on the same net   -> expect "closed"
//   isolation : pads on neighbouring nets  -> expect "open"
// Pairs are ordered nearest-first so the arms travel as little as possible.

"use strict";

const dist = (a, b) => Math.hypot(a.x - b.x, a.y - b.y);

function buildTestPlan(board, opts = {}) {
  const maxTests = opts.maxTests || 120;
  const minTipSpacing = opts.minTipSpacing ?? 2.0; // mm: closer than this, the probe holders collide

  // Prefer TPx test points when the board has them; otherwise every netted pad
  let pads = board.pads.filter((p) => p.isTestPoint);
  const usingTestPoints = pads.length >= 2;
  if (!usingTestPoints) pads = board.pads;

  const byNet = new Map();
  for (const p of pads) {
    if (!byNet.has(p.net)) byNet.set(p.net, []);
    byNet.get(p.net).push(p);
  }

  const tests = [];
  const skipped = [];
  const add = (a, b, kind) => {
    if (dist(a, b) < minTipSpacing) { skipped.push({ a: a.label, b: b.label, why: "pads too close for both probes" }); return; }
    // probe A (arm 0) takes the left pad, probe B (arm 1) the right pad
    const [pa, pb] = a.x <= b.x ? [a, b] : [b, a];
    tests.push({ a: pa, b: pb, kind, expect: kind === "continuity" ? "closed" : "open" });
  };

  // continuity: chain each net's pads by nearest neighbour
  for (const [, list] of byNet) {
    if (list.length < 2) continue;
    const rest = list.slice(1);
    let cur = list[0];
    while (rest.length) {
      rest.sort((p, q) => dist(cur, p) - dist(cur, q));
      const next = rest.shift();
      add(cur, next, "continuity");
      cur = next;
    }
  }

  // isolation: each net against its nearest other net (closest pad pair) — where shorts usually happen
  const nets = [...byNet.keys()];
  const done = new Set();
  for (const n1 of nets) {
    let best = null;
    for (const n2 of nets) {
      if (n1 === n2) continue;
      for (const p of byNet.get(n1)) for (const q of byNet.get(n2)) {
        const d = dist(p, q);
        if (!best || d < best.d) best = { p, q, d, n2 };
      }
    }
    if (!best) continue;
    const key = [n1, best.n2].sort().join("|");
    if (done.has(key)) continue;
    done.add(key);
    add(best.p, best.q, "isolation");
  }

  // order: nearest midpoint next, starting from the board's top-left
  const mid = (t) => ({ x: (t.a.x + t.b.x) / 2, y: (t.a.y + t.b.y) / 2 });
  const ordered = [];
  let at = { x: board.outline.minX, y: board.outline.minY };
  const pool = tests.slice();
  while (pool.length) {
    pool.sort((s, t) => dist(at, mid(s)) - dist(at, mid(t)));
    const t = pool.shift();
    ordered.push(t);
    at = mid(t);
  }

  const capped = ordered.slice(0, maxTests).map((t, i) => ({
    ...t,
    id: i + 1,
    // name in natural order (TP1 to TP2) whichever probe takes which pad
    name: [t.a.label, t.b.label].sort((p, q) => p.localeCompare(q, undefined, { numeric: true })).join(" to "),
    status: "waiting",
  }));
  return { tests: capped, skipped, usingTestPoints, truncated: ordered.length > maxTests, padsUsed: pads };
}

// Board millimetres -> machine (deck) coordinates sent to the arms.
// The clamp centres the board, so the board's centre lands on the clamp centre.
// KiCad y points down; the machine's y points away from the arm bases, so it is flipped.
function boardToMachine(board, p, cfg) {
  const cx = (board.outline.minX + board.outline.maxX) / 2;
  const cy = (board.outline.minY + board.outline.maxY) / 2;
  return {
    x: +(cfg.clampX + (p.x - cx)).toFixed(2),
    y: +(cfg.clampY - (p.y - cy)).toFixed(2),
  };
}

window.TestPlan = { buildTestPlan, boardToMachine, dist };
