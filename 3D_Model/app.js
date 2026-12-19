// Interactive 3D model of the tester. All sizes are in mm and come from the SOMA model (z is up).
{
const $ = id => document.getElementById(id);
const calm = matchMedia('(prefers-reduced-motion: reduce)').matches;

// ---------- Arm geometry ----------
const L1 = Math.hypot(27, 13), L2 = Math.hypot(27, 35);          // crank and follower, hole to hole
const HOME = { '-1': [-10, -14.5], '1': [10, -14.5] };           // probe tips in the model
const ASIDE = { '-1': [-24, -14.5], '1': [24, -14.5] };         // where an arm waits when the other needs the space
const UP = 6, TOUCH = -2.2;                                      // probe height: raised, and touching the board
const spin = (x, y, a) => [x * Math.cos(a) - y * Math.sin(a), x * Math.sin(a) + y * Math.cos(a)];

// Cranks and followers for one arm when its middle bolt is at M. s = -1 left, 1 right
function links(s, M) {
  const out = {};
  for (const k of [-1, 1]) {
    const A = [s * 67, k * 22], dx = M[0] - A[0], dy = M[1] - A[1], d = Math.hypot(dx, dy);
    if (d > L1 + L2 - 0.4 || d < L2 - L1 + 0.4) return null;
    const a = (L1 * L1 - L2 * L2 + d * d) / (2 * d), h = Math.sqrt(L1 * L1 - a * a) * -s * k;
    const B = [A[0] + (a * dx - h * dy) / d, A[1] + (a * dy + h * dx) / d];
    out[k] = { A, B, crank: Math.atan2(B[1] - A[1], B[0] - A[0]) - Math.atan2(k * 13, -s * 27),
      follower: Math.atan2(M[1] - B[1], M[0] - B[0]) - Math.atan2(-k * 35, -s * 27) };
  }
  return out;
}
// Full arm position that puts the probe tip on a point. The platform turns with the rear follower.
function solve(s, tip) {
  let off = [-s * 3, -14.5];
  for (let i = 0; i < 40; i++) {
    const M = [tip[0] - off[0], tip[1] - off[1]], l = links(s, M);
    if (!l) return null;
    const turn = l[1].follower, next = spin(-s * 3, -14.5, turn), err = Math.hypot(next[0] - off[0], next[1] - off[1]);
    if (err < 0.005) return segGap(l[-1].A, l[-1].B, l[1].A, l[1].B) < 19.2 ? null : { M, turn, ...l };
    off = [off[0] + (next[0] - off[0]) * 0.6, off[1] + (next[1] - off[1]) * 0.6];
  }
  return null;
}
function pointSeg(p, a, b) {
  const x = b[0] - a[0], y = b[1] - a[1], t = Math.max(0, Math.min(1, ((p[0] - a[0]) * x + (p[1] - a[1]) * y) / (x * x + y * y)));
  return Math.hypot(p[0] - a[0] - t * x, p[1] - a[1] - t * y);
}
const segGap = (a, b, c, d) => Math.min(pointSeg(a, c, d), pointSeg(b, c, d), pointSeg(c, a, b), pointSeg(d, a, b));
// The two lift platforms must never touch (separating-axis test with 1 mm of space)
function clash(L, R) {
  const box = (s, p) => [[2, -45.5], [32, -45.5], [32, 7.5], [2, 7.5]].map(([x, y]) => { const q = spin(s * (x - 13), y, p.turn); return [p.M[0] + q[0], p.M[1] + q[1]]; });
  const a = box(-1, L), b = box(1, R);
  for (const t of [L.turn, L.turn + Math.PI / 2, R.turn, R.turn + Math.PI / 2]) {
    const on = q => q.map(p => p[0] * Math.cos(t) + p[1] * Math.sin(t)), u = on(a), v = on(b);
    if (Math.min(...u) > Math.max(...v) + 1 || Math.min(...v) > Math.max(...u) + 1) return false;
  }
  return true;
}

// ---------- State ----------
const arms = { '-1': { tip: [...HOME[-1]], z: UP }, '1': { tip: [...HOME[1]], z: UP } };
let size = 35, explode = 0, job = 0;
// Pads of demo_3_pads_35x35.kicad_pcb, measured from the board centre
const PADS = { TP1: [-13, 9], TP2: [13, -5], TP3: [13, -13] };
const padAt = n => PADS[n].map(v => v * size / 35);
const sideName = s => s < 0 ? 'Left' : 'Right';
const say = t => { $('status').textContent = t; };

// ---------- Scene ----------
const scene = new THREE.Scene(), view = $('view');
const camera = new THREE.PerspectiveCamera(32, 1, 5, 3000);
camera.up.set(0, 0, 1);
const renderer = new THREE.WebGLRenderer({ antialias: true, alpha: true });
renderer.setPixelRatio(Math.min(devicePixelRatio, 2));
renderer.shadowMap.enabled = true;
view.append(renderer.domElement);
const controls = new THREE.OrbitControls(camera, renderer.domElement);
controls.target.set(0, 0, 45);
controls.minDistance = 120; controls.maxDistance = 900;
controls.addEventListener('change', () => { dirty = true; });
scene.add(new THREE.HemisphereLight(0xffffff, 0x8a9490, 2.2));
const sun = new THREE.DirectionalLight(0xffffff, 2.4);
sun.position.set(-120, -170, 320); sun.castShadow = true;
sun.shadow.mapSize.set(2048, 2048); sun.shadow.bias = -0.0005; sun.shadow.normalBias = 0.6;
Object.assign(sun.shadow.camera, { left: -150, right: 150, top: 150, bottom: -150, near: 50, far: 700 });
scene.add(sun);
const floor = new THREE.Mesh(new THREE.PlaneGeometry(900, 900), new THREE.ShadowMaterial({ opacity: 0.2 }));
floor.receiveShadow = true; scene.add(floor);
let dirty = true;

// ---------- Parts ----------
const parts = {};   // name -> { node, centre, mesh }
const pads = new THREE.Group();
const JOBS = [
  [/wrist platform/, 'Carries the probe and its lift servo at the end of the arm.'],
  [/wrist axle/, 'Joins the two followers and the platform.'],
  [/elbow 685ZZ/, 'Bearing between crank and follower. 5 × 11 × 5 mm.'],
  [/elbow pin/, 'Pin through the elbow bearing.'],
  [/crank/, 'Turned by an MG995 servo. 29.97 mm between holes.'],
  [/follower/, 'Links the crank to the probe platform. 44.20 mm between holes.'],
  [/lift pinion/, 'Gear on the lift servo. Moves the toothed rack up and down. 12 teeth.'],
  [/probe rack/, 'Toothed rack that carries the probe pin up and down.'],
  [/spring probe/, 'Spring probe pin that touches the test point.'],
  [/MG90S clamp/, 'MG90S servo that drives this side of the clamp.'],
  [/MG90S/, 'MG90S servo that lifts the probe.'],
  [/MG995/, 'MG995 servo that turns one crank.'],
  [/output hub/, 'Output of the MG995 servo.'],
  [/packing plate/, 'Spacer under the lift servo.'],
  [/servo saddle/, 'Holds an MG995 servo at its top.'],
  [/saddle rib/, 'Supports the servo saddle.'],
  [/cradle shelf/, 'Fixes the servo mount to the work deck.'],
  [/locating foot/, 'Key that positions the shelf on the deck.'],
  [/L seat/, 'The board rests on this corner of the clamp.'],
  [/L fence/, 'Pushes against two edges of the board.'],
  [/toothed rack/, 'Slides the clamp corner along the diagonal slot.'],
  [/slide key/, 'Runs in the diagonal slot and keeps the clamp straight.'],
  [/drive pinion/, 'Gear that moves the clamp rack. 18 teeth.'],
  [/clamp saddle|saddle hanger|servo hub/, 'Mounts the clamp servo under the deck.'],
  [/Work deck/, 'Base plate, 100 × 100 mm, 3 mm acrylic.'],
  [/Case wall/, 'Side of the base, with ports for the wires.'],
  [/Bare board/, 'The board under test. Click it to send a probe there.'],
];
const CORNER = { LF: 'Left front', LB: 'Left rear', RF: 'Right front', RB: 'Right rear' };
const title = n => n.replace(/^(LF|LB|RF|RB) /, (_, c) => CORNER[c] + ' ').replace(/ rib -?1$/, ' rib').replace(/ (outline|envelope|example)$/, '').replace('Bare board', 'Circuit board');

// Moves a part: turn by a about the point (px, py), then shift
const m1 = new THREE.Matrix4(), m2 = new THREE.Matrix4();
function place(name, px = 0, py = 0, a = 0, x = 0, y = 0, z = 0, inner) {
  const p = parts[name], c = p.centre, e = explode;
  m1.makeTranslation(px + x + c.x * 0.75 * e, py + y + c.y * 0.75 * e, z + (c.z - 42) * 2.1 * e);
  m1.multiply(m2.makeRotationZ(a)).multiply(m2.makeTranslation(-px, -py, 0));
  if (inner) m1.multiply(inner);
  p.node.matrix.copy(m1); p.node.matrixWorldNeedsUpdate = true;
}
function pose() {
  if (!parts['Work deck']) return;
  for (const n in parts) place(n);
  for (const s of [-1, 1]) {
    const S = sideName(s), arm = arms[s], p = solve(s, arm.tip);
    if (!p) continue;
    for (const k of [-1, 1]) {
      const l = p[k], n = `${S} ${k < 0 ? 'front' : 'rear'}`, bx = l.B[0] - s * 40, by = l.B[1] - k * 35;
      place(`${n} crank`, l.A[0], l.A[1], l.crank);
      place(`${n} follower`, s * 40, k * 35, l.follower, bx, by);
      place(`${n} elbow 685ZZ`, 0, 0, 0, bx, by);
      place(`${n} elbow pin`, 0, 0, 0, bx, by);
    }
    const mx = p.M[0] - s * 13, my = p.M[1], at = (n, z, inner) => place(`${S} ${n}`, s * 13, 0, p.turn, mx, my, z, inner);
    for (const n of ['wrist axle', 'wrist platform', 'servo packing plate', 'MG90S envelope']) at(n, 0);
    at('probe rack outline', arm.z); at('spring probe envelope', arm.z);
    const gear = new THREE.Matrix4().makeTranslation(s * 21.9, 0, 90.1)
      .multiply(new THREE.Matrix4().makeRotationY(s * arm.z / 6)).multiply(new THREE.Matrix4().makeTranslation(-s * 21.9, 0, -90.1));
    at('lift pinion outline', 0, gear);
  }
  const slide = (size - 32) / 2, turn = slide * Math.SQRT2 / 9;
  for (const [n, s] of [['Lower left', -1], ['Upper right', 1]]) {
    for (const q of ['L seat', 'L fence', 'toothed rack', 'slide key']) place(`${n} ${q}`, 0, 0, 0, s * slide, s * slide);
    const c = parts[`${n} drive pinion`].axis;
    place(`${n} drive pinion`, c[0], c[1], turn);
  }
  place('Bare board example', 0, 0, 0, 0, 0, 0, new THREE.Matrix4().makeScale(size / 32, size / 32, 1));
  pads.scale.set(size / 35, size / 35, 1);
  pads.position.z = 45.85 + (45 - 42) * 2.1 * explode;
  dirty = true;
}

function padLabel(text) {
  const c = document.createElement('canvas'); c.width = 128; c.height = 64;
  const g = c.getContext('2d'); g.font = '700 40px "Segoe UI",sans-serif'; g.fillStyle = '#fff'; g.textAlign = 'center'; g.textBaseline = 'middle'; g.fillText(text, 64, 34);
  const t = new THREE.CanvasTexture(c); t.colorSpace = THREE.SRGBColorSpace;
  return new THREE.Mesh(new THREE.PlaneGeometry(7, 3.5), new THREE.MeshBasicMaterial({ map: t, transparent: true, depthWrite: false }));
}

const bytes = Uint8Array.from(atob(window.MODEL_GLB), c => c.charCodeAt(0));
new THREE.GLTFLoader().parse(bytes.buffer, '', gltf => {
  const nodes = [];
  gltf.scene.traverse(o => { if (/^\d+:?[A-Z]/.test(o.name) && !/^\d/.test(o.parent.name)) nodes.push(o); });
  for (const node of nodes) {
    const name = node.name.replace(/^\d+:?/, '').replace(/_/g, ' ').replace(/ \d+$/, m => /wall|rib/.test(node.name) ? m : '');
    const centre = new THREE.Box3().setFromObject(node).getCenter(new THREE.Vector3());
    node.matrixAutoUpdate = false;
    let mesh;
    node.traverse(o => { if (o.isMesh) { mesh = o; o.castShadow = o.receiveShadow = true; o.material.side = THREE.DoubleSide; } o.userData.part = name; });
    parts[name] = { node, centre, mesh };
  }
  const at = Math.SQRT1_2, U = 16 * Math.SQRT2, V = 13.1;         // clamp gear centres, from the model script
  parts['Lower left drive pinion'].axis = [-(U - V) * at, -(U + V) * at];
  parts['Upper right drive pinion'].axis = [(U - V) * at, (U + V) * at];
  for (const [n, [x, y]] of Object.entries(PADS)) {
    const d = new THREE.Mesh(new THREE.CircleGeometry(2.5, 40), new THREE.MeshStandardMaterial({ color: 0xe0b04a, roughness: 0.35, metalness: 0.3 }));
    d.position.set(x, y, 0); d.receiveShadow = true;
    const t = padLabel(n); t.position.set(x + (x < 0 ? 6 : -6), y, 0.05);
    pads.add(d, t);
  }
  scene.add(gltf.scene, pads);
  pose(); look('iso'); resize();
  info(null);
}, e => { $('part').innerHTML = '<b>The 3D model could not be loaded.</b>'; console.error(e); });

// ---------- Camera ----------
const VIEWS = { iso: [-0.62, -1, 0.78], top: [0, -0.001, 1], front: [0, -1, 0.22], side: [-1, 0, 0.22] };
let current = 'iso';
function look(v) {
  current = v;
  const d = new THREE.Vector3(...VIEWS[v]).normalize(), half = THREE.MathUtils.degToRad(camera.fov / 2);
  const wide = v === 'side' ? 68 : v === 'iso' ? 98 : 92, high = v === 'top' ? 68 : v === 'iso' ? 78 : 62, grow = 1 + explode * 0.95;
  const dist = Math.max(high / Math.tan(half), wide / (Math.tan(half) * camera.aspect)) * 1.12 * grow + 30;
  controls.maxDistance = Math.max(900, dist * 1.3);
  controls.target.set(0, 0, 48 + (v === 'top' ? 0 : explode * 12));
  camera.position.copy(controls.target).addScaledVector(d, dist);
  controls.update(); dirty = true;
  for (const b of document.querySelectorAll('[data-v]')) b.setAttribute('aria-pressed', b.dataset.v === v);
}
controls.addEventListener('start', () => { current = null; for (const b of document.querySelectorAll('[data-v]')) b.setAttribute('aria-pressed', false); });
for (const b of document.querySelectorAll('[data-v]')) b.onclick = () => look(b.dataset.v);
function resize() {
  const w = view.clientWidth, h = view.clientHeight;
  if (!w || !h) return;
  renderer.setSize(w, h); camera.aspect = w / h;
  camera.setViewOffset(w, h, 0, innerWidth <= 820 ? h * 0.06 : 0, w, h);   // keeps the model clear of the buttons
  if (current) look(current);
  dirty = true;
}
const sizeWatch = new ResizeObserver(resize); sizeWatch.observe(view);

// ---------- Moves ----------
// Every new action stops the one before it
function tween(id, ms, step) {
  if (calm) ms = 0;
  return new Promise((ok, stop) => {
    const t0 = performance.now();
    const go = () => {
      if (id !== job) return stop('stopped');
      const t = ms ? Math.min(1, (performance.now() - t0) / ms) : 1;
      step(t * t * (3 - 2 * t)); pose();
      t < 1 ? setTimeout(go, 16) : ok();
    };
    go();
  });
}
function probe(id, s, z) { const a = arms[s], from = a.z; return from === z ? Promise.resolve() : tween(id, 450, t => { a.z = from + (z - from) * t; }); }
// Moves one or both arms together. targets: { '-1': [x, y], '1': [x, y] }. Probes go up first.
async function go(id, targets) {
  const ss = Object.keys(targets);
  await Promise.all(ss.map(s => probe(id, s, UP)));
  const from = {}; let far = 0;
  for (const s of ss) { from[s] = [...arms[s].tip]; far = Math.max(far, Math.hypot(targets[s][0] - from[s][0], targets[s][1] - from[s][1])); }
  if (far < 0.01) return;
  const at = t => Object.fromEntries([-1, 1].map(s => [s, targets[s] ? [0, 1].map(i => from[s][i] + (targets[s][i] - from[s][i]) * t) : arms[s].tip]));
  for (let i = 1; i <= 20; i++) if (!safe(at(i / 20))) throw 'unsafe';
  await tween(id, 350 + far * 28, t => { const p = at(t); for (const s of ss) arms[s].tip = p[s]; });
}
function safe(tips) { const l = solve(-1, tips[-1]), r = solve(1, tips[1]); return !!l && !!r && !clash(l, r); }
function start(f) {
  const id = ++job;
  $('run').textContent = 'Play the test';
  return f(id).catch(e => {
    if (e === 'stopped') return;
    if (e === 'unsafe') say('That spot is out of reach. The arms are too short for the top middle of the board.'); else { console.error(e); say('Something went wrong. Press Home and try again.'); }
    if (id === job) $('run').textContent = 'Play the test';
  }).finally(buttons);
}
const wait = (id, ms) => new Promise((ok, stop) => setTimeout(() => id === job ? ok() : stop('stopped'), ms));
async function homeBoth(id) {
  const both = { '-1': HOME[-1], '1': HOME[1] };
  try { await go(id, both); } catch (e) { if (e !== 'unsafe') throw e; await go(id, { '-1': ASIDE[-1], '1': ASIDE[1] }); await go(id, both); }
}

// Sends the nearest arm that can reach the point
async function touch(id, x, y) {
  const order = x < 0 ? [-1, 1] : [1, -1];
  for (const s of order) {
    const tips = { [s]: [x, y], [-s]: arms[-s].tip }, cleared = { [s]: [x, y], [-s]: ASIDE[-s] };
    if (!safe(tips) && !safe(cleared)) continue;
    say(`${sideName(s)} probe going to the spot you clicked.`);
    try { await go(id, { [s]: [x, y] }); }
    catch (e) { if (e !== 'unsafe') throw e; await go(id, { [-s]: ASIDE[-s] }); await go(id, { [s]: [x, y] }); }
    await probe(id, s, TOUCH);
    say(`${sideName(s)} probe is on the board.`);
    return;
  }
  throw 'unsafe';
}
$('run').onclick = () => {
  if ($('run').textContent === 'Stop') { job++; $('run').textContent = 'Play the test'; say('Stopped.'); buttons(); return; }
  start(async id => {
    $('run').textContent = 'Stop';
    if (explode) { const from = explode; await tween(id, 600, t => { setExplode(from * (1 - t)); }); }
    say('The clamp opens to take the board.');
    const s0 = size; await Promise.all([homeBoth(id), tween(id, 700, t => setSize(s0 + (43 - s0) * t))]);
    say('The clamp closes on a 35 × 35 mm board.');
    await tween(id, 1100, t => setSize(43 - 8 * t));
    for (const [r, text] of [['TP2', 'connected'], ['TP3', 'separate']]) {
      say(`Moving the probes to TP1 and ${r}.`);
      await go(id, { '-1': padAt('TP1'), '1': padAt(r) });
      await Promise.all([probe(id, -1, TOUCH), probe(id, 1, TOUCH)]);
      say(`Probes on TP1 and ${r}. In the design, these two pads are ${text}.`);
      await wait(id, 2200);
    }
    await homeBoth(id);
    say('Finished. Both arms are back home.');
    $('run').textContent = 'Play the test';
  });
};
$('home').onclick = () => start(async id => { say('Going home.'); await homeBoth(id); say('Both arms are home.'); });

// ---------- Arm buttons and keys ----------
const DIR = [['up', 0, 1, '↑'], ['left', -1, 0, '←'], ['down', 0, -1, '↓'], ['right', 1, 0, '→']];
$('arms').innerHTML = [-1, 1].map(s => `<div><h3>${sideName(s)} arm</h3><div class="pad">${DIR.map(([n, x, y, c]) => `<button data-s="${s}" data-x="${x}" data-y="${y}" aria-label="${sideName(s)} arm ${n}">${c}</button>`).join('')}</div><button class="probe" id="probe${s}">Lower probe</button></div>`).join('');
function buttons() { for (const s of [-1, 1]) $('probe' + s).textContent = arms[s].z < 1 ? 'Raise probe' : 'Lower probe'; }
function nudge(s, x, y) {
  const a = arms[s], to = [a.tip[0] + x * 1.5, a.tip[1] + y * 1.5];
  if (a.z < UP) { start(async id => { await probe(id, s, UP); }); return; }
  job++; $('run').textContent = 'Play the test';
  if (Math.max(Math.abs(to[0]), Math.abs(to[1])) > 24 || !safe({ [s]: to, [-s]: arms[-s].tip })) return say(`${sideName(s)} arm cannot go further that way.`);
  a.tip = to; pose(); say(`${sideName(s)} arm moving.`);
}
const toggle = s => start(async id => {
  const down = arms[s].z >= 1, half = size / 2, [x, y] = arms[s].tip;
  if (down && (Math.abs(x) > half || Math.abs(y) > half)) return say('Move the probe over the board first.');
  await probe(id, s, down ? TOUCH : UP); say(`${sideName(s)} probe ${down ? 'down' : 'up'}.`);
});
for (const s of [-1, 1]) $('probe' + s).onclick = () => toggle(s);
let held;
const letGo = () => clearInterval(held);
for (const b of document.querySelectorAll('[data-s]')) {
  const f = () => nudge(+b.dataset.s, +b.dataset.x, +b.dataset.y);
  b.onpointerdown = () => { letGo(); f(); held = setInterval(f, 70); };
  b.onclick = e => { if (e.detail === 0) f(); };                 // keyboard press
  for (const e of ['pointerup', 'pointerleave', 'pointercancel']) b.addEventListener(e, letGo);
}
addEventListener('blur', letGo);
const KEYS = { w: [-1, 0, 1], a: [-1, -1, 0], s: [-1, 0, -1], d: [-1, 1, 0], arrowup: [1, 0, 1], arrowleft: [1, -1, 0], arrowdown: [1, 0, -1], arrowright: [1, 1, 0] };
addEventListener('keydown', e => {
  if (e.ctrlKey || e.metaKey || e.altKey || e.target.type === 'range') return;
  const k = e.key.toLowerCase();
  if (KEYS[k]) { e.preventDefault(); nudge(...KEYS[k]); }
  else if (!e.repeat && (k === 'q' || k === 'o')) toggle(k === 'q' ? -1 : 1);
});

// ---------- Sliders and switches ----------
function setSize(v) {
  size = v; $('size').value = v; $('sizeOut').textContent = `${(+v).toFixed(v % 1 ? 1 : 0)} × ${(+v).toFixed(v % 1 ? 1 : 0)} mm`;
}
function setExplode(v) { explode = v; $('explode').value = v * 100; $('explodeOut').textContent = `${Math.round(v * 100)}%`; if (current) look(current); }
$('size').oninput = e => { job++; $('run').textContent = 'Play the test'; for (const s of [-1, 1]) arms[s].z = UP; setSize(+e.target.value); pose(); buttons(); };
$('explode').oninput = e => { setExplode(e.target.value / 100); pose(); };
const show = (id, test) => { $(id).onchange = e => { for (const n in parts) if (test.test(n)) parts[n].node.visible = e.target.checked; dirty = true; }; };
show('showCase', /^Case wall/); show('showMotors', /MG995|MG90S/); show('showDeck', /^Work deck/);

// ---------- Clicking ----------
let picked;
function info(name) {
  if (picked) parts[picked].mesh.material.emissive.set(0);
  picked = name;
  const box = $('part'); box.textContent = '';
  const b = document.createElement('b'), s = document.createElement('span');
  b.textContent = name ? title(name) : '82 parts, 8 servo motors';
  box.classList.toggle('hint', !name);
  s.textContent = name ? (JOBS.find(([r]) => r.test(name)) || [0, ''])[1] : 'Click any part to see what it does.';
  box.append(b, s);
  if (name) parts[name].mesh.material.emissive.set(0x5a2c00);
  dirty = true;
}
const ray = new THREE.Raycaster(); let downAt;
renderer.domElement.addEventListener('pointerdown', e => { downAt = [e.clientX, e.clientY]; });
renderer.domElement.addEventListener('pointerup', e => {
  if (!downAt || Math.hypot(e.clientX - downAt[0], e.clientY - downAt[1]) > 5) return;
  const r = renderer.domElement.getBoundingClientRect();
  ray.setFromCamera(new THREE.Vector2((e.clientX - r.left) / r.width * 2 - 1, 1 - (e.clientY - r.top) / r.height * 2), camera);
  const hit = ray.intersectObjects(Object.values(parts).filter(p => p.node.visible).map(p => p.mesh), false)[0];
  if (!hit) return info(null);
  const name = hit.object.userData.part;
  info(name);
  if (name === 'Bare board example' && !explode) start(id => touch(id, hit.point.x, hit.point.y));
});

setSize(35); setExplode(0); buttons();
(function draw() { requestAnimationFrame(draw); if (dirty) { dirty = false; renderer.render(scene, camera); } })();
window.tester = { arms, parts, solve, safe, clash, camera, touch: (x, y) => start(id => touch(id, x, y)), render: () => renderer.render(scene, camera), HOME, PADS };
}
