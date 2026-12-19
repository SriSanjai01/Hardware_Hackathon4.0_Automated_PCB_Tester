/*
 * Bare PCB Testing Kit - ESP32-C6: corrected copy of the submitted code (PREVIEW, not bench-tested)
 * Board: "ESP32C6 Dev Module", USB CDC On Boot: Enabled.  Library: ArduinoJson 7.
 *
 * Wi-Fi name and password come from the dashboard (Join Wi-Fi card) and stay in flash.
 *
 *   GET  /status            state, counts, clamp, current test
 *   GET  /results?from=N    results from number N onwards
 *   POST /test              {"jobId","board":{"width","height"},"tests":[{"id","net","expect","p1":{x,y},"p2":{x,y}}]}
 *   POST /stop              stop, raise the probes, park. The clamp stays as it is
 *   POST /off               cut the signal to every servo at once
 *   POST /home              raise the probes, park the arms
 *   GET  /plan?x1=&y1=&x2=&y2=&w=&h=   servo angles for two pads, nothing moves
 *   GET  /servo?id=0&angle=90   bench test, one servo
 *   POST /lift?side=0&delta=2   nudge one up/down servo (side 0 = GPIO18, 1 = GPIO19)
 *   POST /save?what=up0|down0|up1|down1|aligned   remember a probe height, or that the tips were seen over the pads
 *   POST /trim?side=0&dx=1&dy=0  shift where one tip goes (side 0 = left arm, 1 = right), mm
 *   POST /over?x1=&y1=&x2=&y2=&w=&h=   put the tips above two pads, probes up
 *   POST /probes?down=1     lower or raise both probes
 *   GET  /touch             are the two tips connected right now
 *   POST /forget            clear the saved heights and shifts
 *
 * No servo is driven at power-up. A servo's FIRST command makes it jump at full speed.
 */
#include <WebServer.h>
#include <ESPmDNS.h>
#include <driver/mcpwm_prelude.h>
#include <vector>
#include "wifi_setup.h"

// ============================ PIN MAP (as wired) =========================
// Positions as seen in the second bench photo: servos 1 and 0 at the top, 3 and 2 at the bottom.
#define PIN_ARM_L_TOP      1   // MG995, left arm, top
#define PIN_ARM_L_BOTTOM   3   // MG995, left arm, bottom
#define PIN_ARM_R_TOP      0   // MG995, right arm, top
#define PIN_ARM_R_BOTTOM   2   // MG995, right arm, bottom
#define PIN_PROBE_L_Z     18   // MG90S up/down servo, left arm (to be confirmed)
#define PIN_PROBE_R_Z     19   // MG90S up/down servo, right arm (to be confirmed)
#define PIN_CLAMP_L       20   // MG90S, top clamp
#define PIN_CLAMP_R       21   // MG90S, bottom clamp
#define PIN_SENSE_DRIVE    6   // left probe tip, through a series resistor
#define PIN_SENSE_READ     7   // right probe tip, through a series resistor

// ========================= CALIBRATION ========================
// /test is refused until the probe heights are saved and the tips were seen over the pads (dashboard, "Set up the probes").
// Clamping and testing are separate steps. The clamps move in slowly until the operator says stop, so any board size works.

// Five-bar arm sizes in mm. BASE_X and L0 are estimates from a photo. Origin = centre of the PCB bed.
const float BASE_X = 22.0f;   // bed centre to the line through one arm's two servo shafts
const float L0 = 134.0f;      // top servo shaft to bottom servo shaft of one arm
const float L1 = 29.97f;      // crank, from the laser drawing
const float L2 = 44.20f;      // follower, from the laser drawing
// Probe tip from its middle bolt when parked. The drawing gives 14.7 mm; the direction is read from the photo.
// Each lift platform must be fixed to the second arm from the TOP servo (GPIO1 left, GPIO0 right): it turns with it.
const float TIP_L_X = 11.6f, TIP_L_Y = 9.0f;
const float TIP_R_X = -11.4f, TIP_R_Y = -9.2f;
const float MIN_TIP_GAP = 2.0f;
const float ARM_CLEARANCE = 24.0f;   // least distance between the centre lines of the two arms (estimate)
const float LIFT_CLEARANCE = 26.0f;  // least distance between the centre lines of the two lift servos (estimate)
const float LIFT_ARM_CLEARANCE = 21.0f;   // least distance from a lift servo to the other arm, centre lines (estimate)
const float PARK_IN = 35.0f;         // parked crank angle, degrees outward
// Crank angle of each arm servo when it is sent to 90 degrees, measured from the bench photo.
// Measure again whenever a crank is taken off and refitted.
const float AT90_L_TOP = 145.6f, AT90_L_BOTTOM = 45.5f, AT90_R_TOP = 44.1f, AT90_R_BOTTOM = 143.9f;

const int MG995_MIN_US = 500, MG995_MAX_US = 2500;
const int MG90_MIN_US = 500, MG90_MAX_US = 2400;

const float BOARD_W_MIN = 10.0f, BOARD_W_MAX = 50.0f;   // also the limits for the board height

const float STEP_DEG = 1.0f;
const int STEP_DELAY_MS = 20;   // one step per servo pulse
const int SETTLE_MS = 200;
const int SENSE_SAMPLES = 10;

// ============================ SERVO ===========================
struct Servo {
  int pin, minUs, maxUs;
  float lo, hi;       // safe angle range
  float jointAt90, dir;  // servo angle = 90 + dir * (joint angle - jointAt90). dir = 1: larger angle turns anticlockwise from above
  float current;
  int mc;             // -1 = LEDC, 0/1 = MCPWM output
  bool on;
};

struct Pt { float x, y; };

// The ESP32-C6 has 6 LEDC channels, so the two clamps use the MCPWM unit.
Servo sArmLT  = { PIN_ARM_L_TOP,    MG995_MIN_US, MG995_MAX_US, 10, 170, AT90_L_TOP, 1, 90, -1, false };
Servo sArmLB  = { PIN_ARM_L_BOTTOM, MG995_MIN_US, MG995_MAX_US, 10, 170, AT90_L_BOTTOM, 1, 90, -1, false };
Servo sArmRT  = { PIN_ARM_R_TOP,    MG995_MIN_US, MG995_MAX_US, 10, 170, AT90_R_TOP, 1, 90, -1, false };
Servo sArmRB  = { PIN_ARM_R_BOTTOM, MG995_MIN_US, MG995_MAX_US, 10, 170, AT90_R_BOTTOM, 1, 90, -1, false };
Servo sClampL = { PIN_CLAMP_L,   MG90_MIN_US, MG90_MAX_US, 10, 170, 90, 1, 90, 0, false };
Servo sClampR = { PIN_CLAMP_R,   MG90_MIN_US, MG90_MAX_US, 10, 170, 90, 1, 90, 1, false };
Servo sProbeL = { PIN_PROBE_L_Z, MG90_MIN_US, MG90_MAX_US, 10, 170, 90, 1, 90, -1, false };
Servo sProbeR = { PIN_PROBE_R_Z, MG90_MIN_US, MG90_MAX_US, 10, 170, 90, 1, 90, -1, false };
Servo *allServos[] = { &sArmLT, &sArmLB, &sArmRT, &sArmRB, &sClampL, &sClampR, &sProbeL, &sProbeR };

mcpwm_timer_handle_t mcTimer = nullptr;
mcpwm_oper_handle_t mcOper = nullptr;
mcpwm_cmpr_handle_t mcCmp[2];
mcpwm_gen_handle_t mcGen[2];

// ========================= JOB / STATE ========================
struct TestItem {
  String id, net, expect;
  float x1, y1, x2, y2;
  const char *status;   // PASS, FAIL, SKIPPED
  bool connected;
  const char *reason;
};

enum State { JOB_IDLE, JOB_PENDING, JOB_RUNNING };
enum Command { CMD_NONE, CMD_TEST, CMD_HOME, CMD_SERVO, CMD_OVER, CMD_PARK, CMD_PROBES, CMD_CLAMP };

// Handlers only record what to do; loop() does it. Everything runs in one task.
State state = JOB_IDLE;
Command command = CMD_NONE;
int cmdServo = 0;
float cmdAngle = 0;
float cmdJoints[4];
bool cmdDown = false;
bool usbMove = false;   // report the end of this move over USB

// Set from the dashboard and kept in flash. Height -1 = not set.
struct Setup { float up[2], down[2], trimX[2], trimY[2]; bool aligned; };
Setup setup_ = { { -1, -1 }, { -1, -1 }, { 0, 0 }, { 0, 0 }, false };
bool heightsSet() { return setup_.up[0] >= 0 && setup_.up[1] >= 0 && setup_.down[0] >= 0 && setup_.down[1] >= 0; }
bool ready() { return heightsSet() && setup_.aligned; }

// 0 = top clamp (GPIO20), 1 = bottom clamp (GPIO21). The directions come from the first firmware and are not measured:
// if a clamp moves the wrong way, reverse it from the dashboard.
const float CLAMP_OPEN[2] = { 110, 70 }, CLAMP_IN[2] = { 20, 160 };
const int CLAMP_STEP_MS = 100;         // 1 degree per step while closing
const uint32_t CLAMP_KEEP_MS = 800;    // closing stops if the dashboard goes quiet for this long
bool clampFlip[2] = { false, false };
bool clampStop = false;
uint32_t clampKeep = 0;
float clampAngle(int k, bool in) { float a = in ? CLAMP_IN[k] : CLAMP_OPEN[k]; return clampFlip[k] ? 180 - a : a; }

void saveSetup() {
  Preferences p;
  p.begin("bench", false);
  p.putBytes("setup", &setup_, sizeof(setup_));
  p.end();
}
void loadSetup() {
  Preferences p;
  Setup x;
  p.begin("bench", false);
  if (p.getBytesLength("setup") == sizeof(x) && p.getBytes("setup", &x, sizeof(x)) == sizeof(x)) setup_ = x;
  p.getBytes("clampflip", clampFlip, sizeof(clampFlip));
  p.end();
}
bool stopRequested = false;   // finish safely: probes up, park
bool signalsCut = false;      // /off: nothing may move until the next command

String jobId, lastError;
const char *clampState = "manual";   // not used yet: the board is placed by hand
float boardW = 0, boardH = 0;
std::vector<TestItem> tests;
int doneCount = 0, passCount = 0, failCount = 0, skipCount = 0, currentTest = -1;

WebServer server(80);
String usbLine;

uint32_t angleToUs(const Servo &s, float angle) {
  return lroundf(s.minUs + (s.maxUs - s.minUs) * (angle / 180.0f));
}

void servoWriteNow(Servo &s, float angle) {
  if (!s.on) return;
  s.current = angle;
  uint32_t us = angleToUs(s, angle);
  if (s.mc >= 0) mcpwm_comparator_set_compare_value(mcCmp[s.mc], us);
  else ledcWrite(s.pin, (uint32_t)(us * 16383UL / 20000UL));
}

bool mcpwmAttach(int k, int pin, uint32_t us) {
  if (!mcTimer) {
    mcpwm_timer_config_t t = {};
    t.clk_src = MCPWM_TIMER_CLK_SRC_DEFAULT;
    t.resolution_hz = 1000000;
    t.period_ticks = 20000;
    t.count_mode = MCPWM_TIMER_COUNT_MODE_UP;
    mcpwm_operator_config_t o = {};
    if (mcpwm_new_timer(&t, &mcTimer) != ESP_OK) { mcTimer = nullptr; return false; }
    if (mcpwm_new_operator(&o, &mcOper) != ESP_OK || mcpwm_operator_connect_timer(mcOper, mcTimer) != ESP_OK ||
        mcpwm_timer_enable(mcTimer) != ESP_OK || mcpwm_timer_start_stop(mcTimer, MCPWM_TIMER_START_NO_STOP) != ESP_OK) return false;
  }
  mcpwm_comparator_config_t c = {};
  c.flags.update_cmp_on_tez = true;
  if (mcpwm_new_comparator(mcOper, &c, &mcCmp[k]) != ESP_OK) return false;
  mcpwm_comparator_set_compare_value(mcCmp[k], us);
  mcpwm_generator_config_t g = {};
  g.gen_gpio_num = (decltype(g.gen_gpio_num))pin;
  if (mcpwm_new_generator(mcOper, &g, &mcGen[k]) != ESP_OK) { mcpwm_del_comparator(mcCmp[k]); return false; }
  mcpwm_generator_set_action_on_timer_event(mcGen[k],
    MCPWM_GEN_TIMER_EVENT_ACTION(MCPWM_TIMER_DIRECTION_UP, MCPWM_TIMER_EVENT_EMPTY, MCPWM_GEN_ACTION_HIGH));
  mcpwm_generator_set_action_on_compare_event(mcGen[k],
    MCPWM_GEN_COMPARE_EVENT_ACTION(MCPWM_TIMER_DIRECTION_UP, mcCmp[k], MCPWM_GEN_ACTION_LOW));
  return true;
}

void servoOff(Servo &s) {
  if (!s.on) return;
  if (s.mc >= 0) { mcpwm_del_generator(mcGen[s.mc]); mcpwm_del_comparator(mcCmp[s.mc]); }
  else ledcDetach(s.pin);
  pinMode(s.pin, OUTPUT);
  digitalWrite(s.pin, LOW);
  s.on = false;
}

bool servoOn(Servo &s, float angle) {
  if (s.on) return true;
  bool ok = s.mc >= 0 ? mcpwmAttach(s.mc, s.pin, angleToUs(s, angle)) : ledcAttach(s.pin, 50, 14);
  if (!ok) { lastError = String("PWM setup failed on GPIO") + s.pin; return false; }
  s.on = true;
  servoWriteNow(s, angle);
  return true;
}

// ====================== MOTION HELPERS ========================
void pump() { server.handleClient(); pollUsb(); wifiSetupLoop(); }

bool halted(bool recovering) { return signalsCut || (stopRequested && !recovering); }

bool waitMs(uint32_t ms, bool recovering = false) {
  uint32_t t0 = millis();
  do { pump(); if (halted(recovering)) return false; delay(1); } while (millis() - t0 < ms);
  return true;
}

// Moves servos together. recovering = true keeps going after /stop, so the probes always come up.
bool moveServos(Servo **list, const float *targets, int n, bool recovering = false) {
  if (halted(recovering)) return false;   // never switch a servo back on after /off
  for (int i = 0; i < n; i++) {
    if (targets[i] < list[i]->lo || targets[i] > list[i]->hi) { lastError = "target past servo limit"; return false; }
    if (!list[i]->on) {
      if (!servoOn(*list[i], list[i]->current) || !waitMs(300, recovering)) return false;
    }
  }
  bool moving = true;
  while (moving) {
    moving = false;
    for (int i = 0; i < n; i++) {
      float diff = targets[i] - list[i]->current;
      if (fabsf(diff) < 0.01f) continue;
      servoWriteNow(*list[i], list[i]->current + constrain(diff, -STEP_DEG, STEP_DEG));
      moving = true;
    }
    if (!waitMs(STEP_DELAY_MS, recovering)) return false;
  }
  return true;
}

bool moveProbes(bool down, bool recovering = false) {
  Servo *l[] = { &sProbeL, &sProbeR };
  if (!heightsSet()) { lastError = "probe heights not set"; return false; }
  const float *t = down ? setup_.down : setup_.up;
  return moveServos(l, t, 2, recovering);
}

// Opens both clamps, or moves them in slowly until clampStop. There is no force sensor: "firm" means the operator stopped them.
bool moveClamps(bool close) {
  Servo *l[] = { &sClampL, &sClampR };
  if (!close) {
    float t[] = { clampAngle(0, false), clampAngle(1, false) };
    for (int k = 0; k < 2; k++) if (!l[k]->on) l[k]->current = t[k];
    clampState = "opening";
    if (!moveServos(l, t, 2)) { clampState = "unknown"; return false; }
    clampState = "open";
    return true;
  }
  if (!l[0]->on || !l[1]->on) { lastError = "open the clamp first"; return false; }
  clampState = "closing";
  clampStop = false;
  clampKeep = millis();
  for (;;) {
    bool moving = false;
    for (int k = 0; k < 2; k++) {
      float diff = clampAngle(k, true) - l[k]->current;
      if (fabsf(diff) < 0.01f) continue;
      servoWriteNow(*l[k], l[k]->current + constrain(diff, -1.0f, 1.0f));
      moving = true;
    }
    if (!waitMs(CLAMP_STEP_MS)) { clampState = "unknown"; return false; }
    if (clampStop) { clampState = "firm"; return true; }
    if (millis() - clampKeep > CLAMP_KEEP_MS) { clampState = "unknown"; lastError = "lost the dashboard, so the clamp stopped"; return false; }
    if (!moving) { clampState = "unknown"; lastError = "fully in, and nobody clicked Closed"; return false; }
  }
}

// Five-bar inverse kinematics (report section 9). lx is along the two servos, ly points away from the other arm.
// Left arm: lx = y, ly = -x - BASE_X. Right arm: lx = -y, ly = x - BASE_X. th1 belongs to the servo at negative lx.
bool fiveBar(float lx, float ly, float &th1, float &th2) {
  float a = L0 / 2 + lx, b = L0 / 2 - lx;
  float da = hypotf(a, ly), db = hypotf(b, ly);
  if (da < 0.01f || db < 0.01f) return false;
  float c1 = (L1 * L1 + da * da - L2 * L2) / (2 * L1 * da);
  float c2 = (L1 * L1 + db * db - L2 * L2) / (2 * L1 * db);
  if (fabsf(c1) > 1 || fabsf(c2) > 1) return false;
  th1 = (atan2f(ly, a) + acosf(c1)) * RAD_TO_DEG;
  th2 = 180.0f - (atan2f(ly, b) + acosf(c2)) * RAD_TO_DEG;
  return true;
}

float jointToServo(const Servo &s, float joint) { return 90.0f + s.dir * (joint - s.jointAt90); }

// ===================== COLLISION PROTECTION ====================
// Order everywhere: left top, left bottom, right top, right bottom. Joint angles in degrees.
Servo *const armServos[] = { &sArmLT, &sArmLB, &sArmRT, &sArmRB };
const float PARK[4] = { 180 - PARK_IN, PARK_IN, PARK_IN, 180 - PARK_IN };

float servoToJoint(const Servo &s, float angle) { return s.jointAt90 + (angle - 90.0f) / s.dir; }

float pointToLine(Pt p, Pt a, Pt b) {
  float dx = b.x - a.x, dy = b.y - a.y, len2 = dx * dx + dy * dy;
  float t = len2 > 0 ? constrain(((p.x - a.x) * dx + (p.y - a.y) * dy) / len2, 0.0f, 1.0f) : 0;
  return hypotf(p.x - a.x - t * dx, p.y - a.y - t * dy);
}

float side(Pt a, Pt b, Pt c) { return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x); }

float lineGap(Pt a, Pt b, Pt c, Pt d) {
  if (side(a, b, c) * side(a, b, d) < 0 && side(c, d, a) * side(c, d, b) < 0) return 0;   // they cross
  return min(min(pointToLine(a, c, d), pointToLine(b, c, d)), min(pointToLine(c, a, b), pointToLine(d, a, b)));
}

// Points shaft1, bolt1, middle bolt, bolt2, shaft2 in bed coordinates. false = the links cannot form this shape.
bool armShape(bool left, float th1, float th2, Pt out[5]) {
  Pt p[5] = { { -L0 / 2, 0 }, { -L0 / 2 + L1 * cosf(th1 * DEG_TO_RAD), L1 * sinf(th1 * DEG_TO_RAD) }, { 0, 0 },
              { L0 / 2 + L1 * cosf(th2 * DEG_TO_RAD), L1 * sinf(th2 * DEG_TO_RAD) }, { L0 / 2, 0 } };
  float dx = p[3].x - p[1].x, dy = p[3].y - p[1].y, d = hypotf(dx, dy);
  if (d < 5 || d > 2 * L2 - 0.5f) return false;
  float h = sqrtf(L2 * L2 - d * d / 4);
  p[2] = { (p[1].x + p[3].x) / 2 + dy / d * h, (p[1].y + p[3].y) / 2 - dx / d * h };
  for (int i = 0; i < 5; i++) out[i] = left ? Pt{ -p[i].y - BASE_X, p[i].x } : Pt{ p[i].y + BASE_X, -p[i].x };
  return true;
}

Pt spin(Pt p, float a) { return { p.x * cosf(a) - p.y * sinf(a), p.x * sinf(a) + p.y * cosf(a) }; }

// How far the second arm from the top servo, and the lift platform on it, has turned since parking (radians)
float turned(bool left, const Pt s[5]) {
  static float parkedAngle[2];
  static bool known = false;
  auto angle = [](bool l, const Pt *q) { const Pt &e = q[l ? 3 : 1]; return atan2f(q[2].y - e.y, q[2].x - e.x); };
  if (!known) {
    Pt p[5];
    armShape(true, PARK[1], PARK[0], p);
    parkedAngle[0] = angle(true, p);
    armShape(false, PARK[2], PARK[3], p);
    parkedAngle[1] = angle(false, p);
    known = true;
  }
  return angle(left, s) - parkedAngle[left ? 0 : 1];
}

Pt offsetFrom(Pt base, Pt off, float a) { Pt q = spin(off, a); return { base.x + q.x, base.y + q.y }; }

// Joint angles that put a probe tip on a point of the bed
bool aimTip(bool left, float x, float y, float &th1, float &th2) {
  const Pt off = left ? Pt{ TIP_L_X, TIP_L_Y } : Pt{ TIP_R_X, TIP_R_Y };
  Pt o = off, s[5];
  x += setup_.trimX[left ? 0 : 1];
  y += setup_.trimY[left ? 0 : 1];
  for (int i = 0; i < 20; i++) {
    float bx = x - o.x, by = y - o.y;   // where the middle bolt must go
    if (!(left ? fiveBar(by, -bx - BASE_X, th1, th2) : fiveBar(-by, bx - BASE_X, th1, th2))) return false;
    if (!armShape(left, th1, th2, s)) return false;
    o = spin(off, turned(left, s));
    if (hypotf(s[2].x + o.x - x, s[2].y + o.y - y) < 0.05f) return true;
  }
  return false;
}

bool poseClear(const float j[4]) {
  Pt l[5], r[5];
  if (!armShape(true, j[1], j[0], l) || !armShape(false, j[2], j[3], r)) return false;
  for (int a = 0; a < 4; a++)
    for (int b = 0; b < 4; b++)
      if (lineGap(l[a], l[a + 1], r[b], r[b + 1]) < ARM_CLEARANCE) return false;
  // lift servo bodies, relative to the middle bolts (estimated from the photo)
  float tl = turned(true, l), tr = turned(false, r);
  // Centre lines stop one half-width before the servo body ends, because the clearance adds a rounded end
  Pt a1 = offsetFrom(l[2], { 4, 12 }, tl), a2 = offsetFrom(l[2], { 12, 32 }, tl);
  Pt b1 = offsetFrom(r[2], { -12, -19 }, tr), b2 = offsetFrom(r[2], { -24, -33 }, tr);
  if (lineGap(a1, a2, b1, b2) < LIFT_CLEARANCE) return false;
  for (int k = 0; k < 4; k++)   // each lift against the other arm
    if (lineGap(a1, a2, r[k], r[k + 1]) < LIFT_ARM_CLEARANCE || lineGap(b1, b2, l[k], l[k + 1]) < LIFT_ARM_CLEARANCE) return false;
  return true;
}

// Follows the same steps as moveServos() and checks every one
bool pathClear(const float from[4], const float to[4]) {
  float j[4];
  memcpy(j, from, sizeof(j));
  for (;;) {
    if (!poseClear(j)) return false;
    bool moving = false;
    for (int i = 0; i < 4; i++) {
      float diff = to[i] - j[i];
      if (fabsf(diff) < 0.01f) continue;
      j[i] += constrain(diff, -STEP_DEG, STEP_DEG);
      moving = true;
    }
    if (!moving) return true;
  }
}

void armsNow(float j[4]) { for (int i = 0; i < 4; i++) j[i] = servoToJoint(*armServos[i], armServos[i]->current); }

bool armsTo(const float j[4], bool recovering = false) {
  float t[4];
  for (int i = 0; i < 4; i++) t[i] = jointToServo(*armServos[i], j[i]);
  return moveServos((Servo **)armServos, t, 4, recovering);
}

// Pulls both arms back. If that is not safe together, one arm goes first.
bool parkArms(bool recovering = false) {
  float now[4];
  armsNow(now);
  if (pathClear(now, PARK)) return armsTo(PARK, recovering);
  float leftFirst[4] = { PARK[0], PARK[1], now[2], now[3] }, rightFirst[4] = { now[0], now[1], PARK[2], PARK[3] };
  for (float *mid : { leftFirst, rightFirst })
    if (pathClear(now, mid) && pathClear(mid, PARK)) return armsTo(mid, recovering) && armsTo(PARK, recovering);
  lastError = "no safe way to park the arms";
  return false;
}

bool goHome(bool recovering = false) { return moveProbes(false, recovering) && parkArms(recovering); }

// Direct when that is clear, otherwise through the parked position
bool moveArmsSafely(const float target[4]) {
  float now[4];
  armsNow(now);
  if (pathClear(now, target)) return armsTo(target);
  return parkArms() && armsTo(target);
}

// PCB coordinates: origin = bottom-left corner of the board, mm, y up. Returns nullptr when the plan is valid.
// The left arm always takes the pad further left, so the arms never cross over.
const char *planProbes(const TestItem &t, float out[4]) {
  if (hypotf(t.x1 - t.x2, t.y1 - t.y2) < MIN_TIP_GAP) return "probe tips too close";
  bool swap = t.x1 > t.x2;
  float ax = (swap ? t.x2 : t.x1) - boardW / 2, ay = (swap ? t.y2 : t.y1) - boardH / 2;
  float bx = (swap ? t.x1 : t.x2) - boardW / 2, by = (swap ? t.y1 : t.y2) - boardH / 2;
  if (!aimTip(true, ax, ay, out[1], out[0])) return "left arm cannot reach";
  if (!aimTip(false, bx, by, out[2], out[3])) return "right arm cannot reach";
  for (int i = 0; i < 4; i++) {
    float a = jointToServo(*armServos[i], out[i]);
    if (a < armServos[i]->lo || a > armServos[i]->hi) return "past a servo limit";
  }
  if (!pathClear(PARK, out) || !pathClear(out, PARK)) return "arms would be too close";
  return nullptr;
}

// ======================== CONTINUITY ==========================
bool readContinuity() {
  digitalWrite(PIN_SENSE_DRIVE, HIGH);
  delay(5);
  int high = 0;
  for (int i = 0; i < SENSE_SAMPLES; i++) { high += digitalRead(PIN_SENSE_READ); delay(2); }
  digitalWrite(PIN_SENSE_DRIVE, LOW);
  return high >= SENSE_SAMPLES * 8 / 10;
}

// ========================= RUN A JOB ==========================
bool runOne(TestItem &t) {   // false = stopped or failed
  float target[4];
  const char *why = planProbes(t, target);
  if (why) { t.reason = why; t.status = "SKIPPED"; skipCount++; return true; }
  if (!moveProbes(false) || !moveArmsSafely(target) || !waitMs(SETTLE_MS)) return false;
  if (!moveProbes(true) || !waitMs(SETTLE_MS)) return false;
  t.connected = readContinuity();
  if (!moveProbes(false)) return false;
  bool pass = t.connected == (t.expect != "isolated");
  t.status = pass ? "PASS" : "FAIL";
  if (pass) passCount++; else failCount++;
  return true;
}

void runJob() {
  bool ok = goHome();
  for (size_t i = 0; ok && i < tests.size(); i++) {
    currentTest = i;
    ok = runOne(tests[i]);
    if (ok) doneCount = i + 1;   // last, so /results never shows a half-finished test
  }
  currentTest = -1;
  // always try to leave the machine safe, also after /stop
  goHome(true);
}

// ======================== HTTP HANDLERS ======================
void sendReply(int code, JsonDocument &doc) {
  String out;
  serializeJson(doc, out);
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Cache-Control", "no-store");
  server.send(code, "application/json", out);
}

void sendFail(int code, const String &error) { JsonDocument d; d["error"] = error; sendReply(code, d); }
void sendOk(int code) { JsonDocument d; d["ok"] = true; sendReply(code, d); }

void handleOptions() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET,POST,OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
  server.send(204);
}

void handleStatus() {
  JsonDocument d;
  d["fw"] = "pcb-tester preview 1.3";
  d["state"] = state == JOB_IDLE ? "IDLE" : state == JOB_PENDING ? "PENDING" : "RUNNING";
  d["calibrated"] = ready();
  for (int i = 0; i < 2; i++) {
    d["setup"]["up"][i] = setup_.up[i];
    d["setup"]["down"][i] = setup_.down[i];
    d["setup"]["trim"][i * 2] = setup_.trimX[i];
    d["setup"]["trim"][i * 2 + 1] = setup_.trimY[i];
    d["setup"]["now"][i] = allServos[6 + i]->on ? allServos[6 + i]->current : -1;
  }
  d["setup"]["aligned"] = setup_.aligned;
  for (int i = 0; i < 4; i++) d["park"][i] = jointToServo(*armServos[i], PARK[i]);
  d["jobId"] = jobId;
  d["done"] = doneCount;
  d["total"] = (int)tests.size();
  d["pass"] = passCount;
  d["fail"] = failCount;
  d["skipped"] = skipCount;
  d["current"] = currentTest;
  d["clamp"] = clampState;
  d["stopped"] = stopRequested || signalsCut;
  d["rssi"] = WiFi.RSSI();
  if (lastError.length()) d["error"] = lastError;
  sendReply(200, d);
}

void handleResults() {
  int from = max(0L, server.arg("from").toInt());
  JsonDocument d;
  d["jobId"] = jobId;
  JsonArray a = d["results"].to<JsonArray>();
  for (int i = from; i < doneCount; i++) {
    const TestItem &t = tests[i];
    JsonObject o = a.add<JsonObject>();
    o["id"] = t.id;
    o["status"] = t.status;
    if (t.reason) o["reason"] = t.reason;
    else o["measured"] = t.connected ? "connected" : "isolated";
  }
  sendReply(200, d);
}

bool accept(Command c) {
  if (state != JOB_IDLE) { sendFail(409, "busy"); return false; }
  command = c;
  state = JOB_PENDING;
  stopRequested = signalsCut = false;
  lastError = "";
  return true;
}

void handleTest() {
  if (state != JOB_IDLE) { sendFail(409, "busy"); return; }
  if (!ready()) { sendFail(409, "finish Set up the probes first"); return; }
  if (!strcmp(clampState, "open")) { sendFail(409, "close the clamp first"); return; }
  JsonDocument doc;
  if (deserializeJson(doc, server.arg("plain"))) { sendFail(400, "bad json"); return; }
  float w = doc["board"]["width"] | 0.0f, h = doc["board"]["height"] | 0.0f;
  if (w < BOARD_W_MIN || w > BOARD_W_MAX || h < BOARD_W_MIN || h > BOARD_W_MAX) { sendFail(400, "board must be 10 x 10 to 50 x 50 mm"); return; }

  std::vector<TestItem> list;
  for (JsonObject o : doc["tests"].as<JsonArray>()) {
    if (!o["p1"]["x"].is<float>() || !o["p1"]["y"].is<float>() || !o["p2"]["x"].is<float>() || !o["p2"]["y"].is<float>()) {
      sendFail(400, "a test has missing coordinates");
      return;
    }
    TestItem t = {};
    t.id = o["id"] | "";
    t.net = o["net"] | "";
    t.expect = o["expect"] | "connected";
    t.x1 = o["p1"]["x"]; t.y1 = o["p1"]["y"];
    t.x2 = o["p2"]["x"]; t.y2 = o["p2"]["y"];
    list.push_back(t);
  }
  if (list.empty()) { sendFail(400, "no tests"); return; }
  if (!accept(CMD_TEST)) return;
  tests.swap(list);
  boardW = w;
  boardH = h;
  jobId = doc["jobId"] | "job";
  doneCount = passCount = failCount = skipCount = 0;
  currentTest = -1;
  sendOk(202);
}

// Calculates a move and reports it. Nothing moves.
void handlePlan() {
  if (state != JOB_IDLE) { sendFail(409, "busy"); return; }
  TestItem t = {};
  t.x1 = server.arg("x1").toFloat(); t.y1 = server.arg("y1").toFloat();
  t.x2 = server.arg("x2").toFloat(); t.y2 = server.arg("y2").toFloat();
  boardW = server.arg("w").toFloat(); boardH = server.arg("h").toFloat();
  float j[4];
  const char *why = planProbes(t, j);
  JsonDocument d;
  if (why) d["reason"] = why;
  else for (int i = 0; i < 4; i++) d["servo"][i] = jointToServo(*armServos[i], j[i]);
  sendReply(200, d);
}

void handleStop() {
  if (state != JOB_IDLE) stopRequested = true;   // nothing to stop when idle
  sendOk(200);
}

void handleOffNow() {
  signalsCut = true;
  for (Servo *s : allServos) servoOff(*s);
  clampState = "unknown";
  for (int i = 0; i < 4; i++) armServos[i]->current = jointToServo(*armServos[i], PARK[i]);   // restart from parked
}

void handleOff() {
  handleOffNow();
  sendOk(200);
}

void handleServoTest() {
  if (!server.hasArg("id") || !server.hasArg("angle")) { sendFail(400, "id and angle needed"); return; }
  int idx = server.arg("id").toInt();
  float angle = server.arg("angle").toFloat();
  if (idx < 0 || idx > 7) { sendFail(400, "id 0-7"); return; }
  float lo = allServos[idx]->lo, hi = allServos[idx]->hi;
  if (!ready()) {   // only near the parked angle (arms) or the middle (lifts and clamps)
    float mid = idx < 4 ? jointToServo(*armServos[idx], PARK[idx]) : 90;
    lo = mid - 10;
    hi = mid + 10;
  }
  if (angle < lo || angle > hi) { sendFail(400, String("angle must be ") + (int)lo + "-" + (int)hi); return; }
  if (ready() && idx < 4) {   // the arms are fitted: only allow a move that keeps them apart
    for (Servo *s : armServos) if (!s->on) { sendFail(409, "park the arms first (/home)"); return; }
    float now[4], to[4];
    armsNow(now);
    memcpy(to, now, sizeof(to));
    to[idx] = servoToJoint(*armServos[idx], angle);
    if (!pathClear(now, to)) { sendFail(409, "arms would be too close"); return; }
  }
  if (!accept(CMD_SERVO)) return;
  cmdServo = idx;
  cmdAngle = angle;
  sendOk(202);
}

void handleHome() {
  if (!heightsSet()) { sendFail(409, "save the probe heights first"); return; }
  if (accept(CMD_HOME)) sendOk(202);
}

// -------- probe set-up from the dashboard --------
int sideArg() { String a = server.arg("side"); return a == "0" ? 0 : a == "1" ? 1 : -1; }

void handleLift() {
  int k = sideArg();
  float delta = server.arg("delta").toFloat();
  if (k < 0 || fabsf(delta) > 5) { sendFail(400, "side 0 or 1, at most 5 degrees at a time"); return; }
  Servo &s = *allServos[6 + k];
  float to = s.on ? s.current + delta : s.current;   // the first press only switches the servo on
  if (to < s.lo || to > s.hi) { sendFail(400, "end of the servo's range"); return; }
  if (!accept(CMD_SERVO)) return;
  cmdServo = 6 + k;
  cmdAngle = to;
  sendOk(202);
}

void handleSave() {
  if (state != JOB_IDLE) { sendFail(409, "busy"); return; }
  String w = server.arg("what");
  if (w == "aligned") {
    if (!heightsSet()) { sendFail(409, "save the probe heights first"); return; }
    setup_.aligned = true;
  } else if (w == "up0" || w == "up1" || w == "down0" || w == "down1") {
    int k = w.endsWith("1");
    if (!allServos[6 + k]->on) { sendFail(409, "move this probe first"); return; }
    (w.startsWith("up") ? setup_.up : setup_.down)[k] = allServos[6 + k]->current;
  } else { sendFail(400, "unknown value"); return; }
  saveSetup();
  sendOk(200);
}

void handleTrim() {
  if (state != JOB_IDLE) { sendFail(409, "busy"); return; }
  int k = sideArg();
  if (k < 0) { sendFail(400, "side 0 or 1"); return; }
  float x = setup_.trimX[k] + server.arg("dx").toFloat(), y = setup_.trimY[k] + server.arg("dy").toFloat();
  if (!(fabsf(x) <= 8 && fabsf(y) <= 8)) { sendFail(400, "at most 8 mm"); return; }
  setup_.trimX[k] = x;
  setup_.trimY[k] = y;
  setup_.aligned = false;   // look again before testing
  saveSetup();
  sendOk(200);
}

// Arms over two pads. With no probe heights saved the lifts are left alone, so they must be off.
const char *startOver(const TestItem &t, float w, float h, bool demo = false) {
  if (state != JOB_IDLE) return "busy";
  if (!demo && !heightsSet() && (sProbeL.on || sProbeR.on)) return "save the probe heights first";
  if (!(w >= BOARD_W_MIN && w <= BOARD_W_MAX && h >= BOARD_W_MIN && h <= BOARD_W_MAX)) return "board must be 10 x 10 to 50 x 50 mm";
  boardW = w;
  boardH = h;
  const char *why = planProbes(t, cmdJoints);
  if (why) return why;
  command = CMD_OVER;
  state = JOB_PENDING;
  stopRequested = signalsCut = false;
  lastError = "";
  return nullptr;
}

void handleOver() {
  TestItem t = {};
  t.x1 = server.arg("x1").toFloat(); t.y1 = server.arg("y1").toFloat();
  t.x2 = server.arg("x2").toFloat(); t.y2 = server.arg("y2").toFloat();
  const char *why = startOver(t, server.arg("w").toFloat(), server.arg("h").toFloat());
  if (why) sendFail(409, why);
  else sendOk(202);
}

void handleProbes() {
  if (!heightsSet()) { sendFail(409, "save the probe heights first"); return; }
  if (!accept(CMD_PROBES)) return;
  cmdDown = server.arg("down") == "1";
  sendOk(202);
}

void handleTouch() {
  if (state != JOB_IDLE) { sendFail(409, "busy"); return; }
  JsonDocument d;
  d["connected"] = readContinuity();
  sendReply(200, d);
}

void handleForget() {
  if (state != JOB_IDLE) { sendFail(409, "busy"); return; }
  setup_ = { { -1, -1 }, { -1, -1 }, { 0, 0 }, { 0, 0 }, false };
  saveSetup();
  sendOk(200);
}

// ============================ USB =============================
// Same JSON lines as flying_probe, for the Join Wi-Fi card. Tests run over Wi-Fi.
void handleUsb(const String &line) {
  JsonDocument m, d;
  if (deserializeJson(m, line)) return;
  String t = m["msg_type"] | "";
  if (t.startsWith("wifi_")) { wifiSetupHandle(m); return; }
  if (t == "hello") {
    d["msg_type"] = "hello";
    d["fw"] = "pcb-tester preview 1.3";
    d["board"] = ESP.getChipModel();
    d["ready"] = false;
    d["reason"] = "tests run over Wi-Fi with this firmware";
  } else if (t == "clamp" && command == CMD_CLAMP && m["action"] == "stop") {   // the operator clicked Closed
    clampStop = true;
    return;
  } else if (t == "clamp_keep") {   // the dashboard is still there
    clampKeep = millis();
    return;
  } else if (t == "clamp") {   // {"action":"open"|"close"|"stop"}; answers clamp_status at the end
    String a = m["action"] | "";
    const char *why = state != JOB_IDLE ? "busy" : a == "stop" ? "the clamp is not moving" : a != "close" && a != "open" ? "action must be open, close or stop" : nullptr;
    if (!why && a == "close" && (!sClampL.on || !sClampR.on)) why = "open the clamp first";
    if (!why) {
      command = CMD_CLAMP;
      cmdDown = a == "close";
      state = JOB_PENDING;
      stopRequested = signalsCut = false;
      lastError = "";
      return;
    }
    d["msg_type"] = "clamp_status";
    d["state"] = "not_firm";
    d["reason"] = why;
  } else if (t == "clamp_setup") {   // {} reads; {"reverse":0} or 1 turns one clamp's direction round; {"tighten":1} or -1 moves both 1 degree
    int k = m["reverse"] | -1, by = m["tighten"] | 0;
    if (state != JOB_IDLE) d["error"] = "busy";
    else if (k == 0 || k == 1) {
      clampFlip[k] = !clampFlip[k];
      clampState = "unknown";
      Preferences p;
      p.begin("bench", false);
      p.putBytes("clampflip", clampFlip, sizeof(clampFlip));
      p.end();
    } else if (by == 1 || by == -1) {
      if (strcmp(clampState, "firm")) d["error"] = "close the clamp first";
      else for (int i = 0; i < 2; i++) {
        Servo &c = *allServos[4 + i];
        float to = c.current + (clampAngle(i, true) > clampAngle(i, false) ? by : -by);
        servoWriteNow(c, constrain(to, 20.0f, 160.0f));
      }
    }
    d["msg_type"] = "clamp_setup";
    d["state"] = clampState;
    for (int i = 0; i < 2; i++) {
      d["now"][i] = allServos[4 + i]->on ? allServos[4 + i]->current : -1;
      d["reversed"][i] = clampFlip[i];
    }
  } else if (t == "over" || t == "park") {   // answers "moved" when the arms have arrived
    const char *why = nullptr;
    if (t == "over") {
      TestItem i = {};
      i.x1 = m["x1"] | 0.0f; i.y1 = m["y1"] | 0.0f; i.x2 = m["x2"] | 0.0f; i.y2 = m["y2"] | 0.0f;
      why = startOver(i, m["w"] | 0.0f, m["h"] | 0.0f, m["demo"] | false);   // demo: the page raises the probes itself
    } else if (state != JOB_IDLE) why = "busy";
    else if (!(m["demo"] | false) && (sProbeL.on || sProbeR.on)) why = "the probes must be up first";
    else { command = CMD_PARK; state = JOB_PENDING; stopRequested = signalsCut = false; lastError = ""; }
    if (!why) { usbMove = true; return; }
    d["msg_type"] = "moved";
    d["error"] = why;
  } else if (t == "lift") {   // {"d":[a,b]} nudges the two up/down servos, at most 5 degrees each; {"d":[0,0]} switches them on
    if (state != JOB_IDLE) d["error"] = "busy";
    else for (int i = 0; i < 2; i++) {
      Servo &z = *allServos[6 + i];
      float by = m["d"][i] | 0.0f;
      if (!z.on) servoOn(z, z.current);   // the first command jumps to the middle position
      else if (fabsf(by) <= 5) servoWriteNow(z, constrain(z.current + by, 20.0f, 160.0f));
      else d["error"] = "at most 5 degrees at a time";
    }
    d["msg_type"] = "lift";
    for (int i = 0; i < 2; i++) d["now"][i] = allServos[6 + i]->on ? allServos[6 + i]->current : -1;
  } else if (t == "off") {   // cut the signal to every servo
    handleOffNow();
    d["msg_type"] = "off";
  } else if (t == "touch") {   // are the two tips connected right now
    d["msg_type"] = "touch";
    if (state == JOB_IDLE) d["connected"] = readContinuity();
    else d["error"] = "busy";
  } else if (t == "stop") {
    if (state != JOB_IDLE) stopRequested = true;
    d["msg_type"] = "stopped";
  } else {
    d["msg_type"] = "error";
    d["cmd"] = t;
    d["error"] = "unknown msg_type";
  }
  serializeJson(d, Serial);
  Serial.println();
}

void pollUsb() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n') { String line = usbLine; usbLine = ""; line.trim(); if (line.length()) handleUsb(line); }
    else if (usbLine.length() < 512) usbLine += c;
  }
}

// ============================ SETUP ===========================
void setup() {
  Serial.begin(115200);
  pinMode(PIN_SENSE_DRIVE, OUTPUT);
  digitalWrite(PIN_SENSE_DRIVE, LOW);
  pinMode(PIN_SENSE_READ, INPUT_PULLDOWN);

  for (int i = 0; i < 4; i++) armServos[i]->current = jointToServo(*armServos[i], PARK[i]);

  loadSetup();
  for (int i = 0; i < 2; i++) if (setup_.up[i] >= 0) allServos[6 + i]->current = setup_.up[i];

  WiFi.mode(WIFI_STA);   // starts the network stack, needed before the web server
  wifiSetupBegin();
  MDNS.begin("openfpt");  // http://openfpt.local

  server.on("/status", HTTP_GET, handleStatus);
  server.on("/results", HTTP_GET, handleResults);
  server.on("/servo", HTTP_GET, handleServoTest);
  server.on("/plan", HTTP_GET, handlePlan);
  server.on("/test", HTTP_POST, handleTest);
  server.on("/stop", HTTP_POST, handleStop);
  server.on("/off", HTTP_POST, handleOff);
  server.on("/home", HTTP_POST, handleHome);
  server.on("/lift", HTTP_POST, handleLift);
  server.on("/save", HTTP_POST, handleSave);
  server.on("/trim", HTTP_POST, handleTrim);
  server.on("/over", HTTP_POST, handleOver);
  server.on("/probes", HTTP_POST, handleProbes);
  server.on("/touch", HTTP_GET, handleTouch);
  server.on("/forget", HTTP_POST, handleForget);
  for (const char *p : { "/test", "/stop", "/off", "/home" }) server.on(p, HTTP_OPTIONS, handleOptions);
  server.begin();
}

void loop() {
  pump();
  if (state == JOB_PENDING) {
    state = JOB_RUNNING;
    if (command == CMD_TEST) runJob();
    else if (command == CMD_HOME) { goHome(); }
    else if (command == CMD_OVER) { if (!heightsSet() || moveProbes(false)) moveArmsSafely(cmdJoints); }
    else if (command == CMD_PARK) parkArms();
    else if (command == CMD_CLAMP) {
      bool ok = moveClamps(cmdDown);
      JsonDocument d;
      d["msg_type"] = "clamp_status";
      d["state"] = ok ? clampState : "not_firm";
      if (!ok) d["reason"] = lastError.length() ? lastError : String("stopped");
      serializeJson(d, Serial);
      Serial.println();
    }
    else if (command == CMD_PROBES) moveProbes(cmdDown);
    else if (command == CMD_SERVO) {
      Servo *l[] = { allServos[cmdServo] };
      float t[] = { cmdAngle };
      if (!l[0]->on) servoOn(*l[0], cmdAngle);   // first command: jumps to the angle
      else moveServos(l, t, 1);
    }
    command = CMD_NONE;
    state = JOB_IDLE;
    if (usbMove) {
      usbMove = false;
      JsonDocument d;
      d["msg_type"] = "moved";
      if (stopRequested || signalsCut) d["error"] = "stopped";
      else if (lastError.length()) d["error"] = lastError;
      serializeJson(d, Serial);
      Serial.println();
    }
  }
  delay(1);
}
