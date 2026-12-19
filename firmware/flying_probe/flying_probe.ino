// Auto-Clamp Dual Flying-Probe PCB Tester: ESP32-C6 firmware
// Arduino IDE: board "ESP32C6 Dev Module", USB CDC On Boot: Enabled, library ArduinoJson 7.
//
// Talks newline-delimited JSON over USB to the dashboard (see README.md).
//
// Safety rules:
//  - No servo pin is driven at power-up. Pins are unset until config_set stores them.
//  - A hobby servo gives no position feedback, so its FIRST pulse makes it jump to that
//    position at full speed. servo_move therefore refuses a first move without "attach":true.
//  - run_test and clamp are refused until "calibrated" has been set.
//  - A target out of reach or past a servo limit is rejected, never clamped to a wrong pad.

#include <ArduinoJson.h>
#include <Preferences.h>
#include <driver/gpio.h>
#include <driver/mcpwm_prelude.h>
#include "wifi_setup.h"

static const char *FW_VERSION = "fpt-fw 0.2";

// ---------- configuration ----------

enum ServoId { ARM_A_L, ARM_A_R, ARM_B_L, ARM_B_R, LIFT_A, LIFT_B, CLAMP_1, CLAMP_2, SERVO_COUNT };
static const char *SERVO_NAMES[SERVO_COUNT] = {
  "arm_a_l", "arm_a_r", "arm_b_l", "arm_b_r", "lift_a", "lift_b", "clamp_1", "clamp_2"
};

struct ServoCfg {
  int pin;         // -1 = not configured
  int minUs;       // hard limits, checked on every move
  int maxUs;
  int homeUs;      // arms: parked. lifts: raised. clamp: open
  int workUs;      // lifts: lowered. clamp: closed. (unused for arms)
  int dir;         // arms: +1 or -1
  float zeroDeg;   // arms: joint angle (IK frame) at homeUs
  float usPerDeg;  // arms: pulse change per degree
};

struct ArmGeom { float baseX, baseY, rotDeg; };

struct Config {
  uint32_t version;
  ServoCfg servo[SERVO_COUNT];
  ArmGeom arm[2];
  float L0, L1, L2;       // crank spacing, crank length, follower length (mm)
  float minTipMm;
  int speedUsPerSec;
  int settleMs;
  int probePin[2];        // -1 = not configured; both must be ADC pins (GPIO0-6)
  bool calibrated;
};

static const uint32_t CFG_VERSION = 1;
Config cfg;
Preferences prefs;

void setDefaults() {
  memset(&cfg, 0, sizeof(cfg));
  cfg.version = CFG_VERSION;
  for (int i = 0; i < SERVO_COUNT; i++) {
    // deliberately narrow limits until each servo has been checked on the bench
    cfg.servo[i] = { -1, 1400, 1600, 1500, 1500, 1, 90.0f, 10.0f };
  }
  cfg.minTipMm = 2.0f;
  cfg.speedUsPerSec = 300;
  cfg.settleMs = 250;
  cfg.probePin[0] = cfg.probePin[1] = -1;
  cfg.calibrated = false;
}

void loadConfig() {
  prefs.begin("fpt", false);
  if (prefs.getBytesLength("cfg") != sizeof(cfg) ||
      prefs.getBytes("cfg", &cfg, sizeof(cfg)) != sizeof(cfg) || cfg.version != CFG_VERSION) {
    setDefaults();
  }
}

bool saveConfig() { return prefs.putBytes("cfg", &cfg, sizeof(cfg)) == sizeof(cfg); }

// ---------- messages ----------

void sendJson(JsonDocument &d) {
  serializeJson(d, Serial);
  Serial.println();
}

void sendError(const String &cmd, const String &error) {
  JsonDocument d;
  d["msg_type"] = "error";
  d["cmd"] = cmd;
  d["error"] = error;
  sendJson(d);
}

void sendClamp(const char *state, const char *reason = nullptr) {
  JsonDocument d;
  d["msg_type"] = "clamp_status";
  d["state"] = state;
  d["sensed"] = false;  // position only: no current sensor is read yet
  if (reason) d["reason"] = reason;
  sendJson(d);
}

void sendProbe(int job, const char *state) {
  JsonDocument d;
  d["msg_type"] = "probe_status";
  d["job_id"] = job;
  d["state"] = state;
  sendJson(d);
}

void sendTestError(int job, const String &error) {
  JsonDocument d;
  d["msg_type"] = "test_result";
  d["job_id"] = job;
  d["status"] = "error";
  d["error"] = error;
  sendJson(d);
}

// ---------- servo output ----------
// The C6 has 6 LEDC channels, so arms and lifts use LEDC and the two clamp servos use MCPWM.

static const int PWM_HZ = 50;
static const int PWM_BITS = 14;

bool attached[SERVO_COUNT] = {};
float posUs[SERVO_COUNT] = {};

mcpwm_timer_handle_t mcTimer = nullptr;
mcpwm_oper_handle_t mcOper = nullptr;
mcpwm_cmpr_handle_t mcCmp[2] = {};
mcpwm_gen_handle_t mcGen[2] = {};

bool mcpwmBegin() {
  if (mcTimer) return true;
  mcpwm_timer_config_t t = {};
  t.group_id = 0;
  t.clk_src = MCPWM_TIMER_CLK_SRC_DEFAULT;
  t.resolution_hz = 1000000;  // 1 tick = 1 us
  t.period_ticks = 1000000 / PWM_HZ;
  t.count_mode = MCPWM_TIMER_COUNT_MODE_UP;
  if (mcpwm_new_timer(&t, &mcTimer) != ESP_OK) { mcTimer = nullptr; return false; }
  mcpwm_operator_config_t o = {};
  o.group_id = 0;
  return mcpwm_new_operator(&o, &mcOper) == ESP_OK &&
         mcpwm_operator_connect_timer(mcOper, mcTimer) == ESP_OK &&
         mcpwm_timer_enable(mcTimer) == ESP_OK &&
         mcpwm_timer_start_stop(mcTimer, MCPWM_TIMER_START_NO_STOP) == ESP_OK;
}

bool mcpwmAttach(int k, int pin, int us) {
  if (!mcpwmBegin()) return false;
  mcpwm_comparator_config_t c = {};
  c.flags.update_cmp_on_tez = true;
  if (mcpwm_new_comparator(mcOper, &c, &mcCmp[k]) != ESP_OK) return false;
  mcpwm_comparator_set_compare_value(mcCmp[k], us);
  mcpwm_generator_config_t g = {};
  g.gen_gpio_num = (decltype(g.gen_gpio_num))pin;
  if (mcpwm_new_generator(mcOper, &g, &mcGen[k]) != ESP_OK) {
    mcpwm_del_comparator(mcCmp[k]);
    return false;
  }
  return mcpwm_generator_set_action_on_timer_event(mcGen[k],
           MCPWM_GEN_TIMER_EVENT_ACTION(MCPWM_TIMER_DIRECTION_UP, MCPWM_TIMER_EVENT_EMPTY, MCPWM_GEN_ACTION_HIGH)) == ESP_OK &&
         mcpwm_generator_set_action_on_compare_event(mcGen[k],
           MCPWM_GEN_COMPARE_EVENT_ACTION(MCPWM_TIMER_DIRECTION_UP, mcCmp[k], MCPWM_GEN_ACTION_LOW)) == ESP_OK;
}

void writeUs(int id, float us) {
  posUs[id] = us;
  if (id >= CLAMP_1) mcpwm_comparator_set_compare_value(mcCmp[id - CLAMP_1], (uint32_t)lroundf(us));
  else ledcWrite(cfg.servo[id].pin, (uint32_t)lroundf(us * (1 << PWM_BITS) * PWM_HZ / 1000000.0f));
}

void detachServo(int id) {
  if (!attached[id]) return;
  if (id >= CLAMP_1) {
    int k = id - CLAMP_1;
    mcpwm_del_generator(mcGen[k]);
    mcpwm_del_comparator(mcCmp[k]);
  } else {
    ledcDetach(cfg.servo[id].pin);
  }
  pinMode(cfg.servo[id].pin, INPUT);
  attached[id] = false;
}

bool attachServo(int id, int us) {
  if (attached[id]) return true;
  bool ok;
  if (id >= CLAMP_1) ok = mcpwmAttach(id - CLAMP_1, cfg.servo[id].pin, us);
  else ok = ledcAttach(cfg.servo[id].pin, PWM_HZ, PWM_BITS);
  if (!ok) return false;
  attached[id] = true;
  writeUs(id, us);
  return true;
}

// ---------- serial input, usable while a move is running ----------

static const size_t MAX_LINE = 1024;
static const int QUEUE_MAX = 6;
String rxLine;
bool rxOverflow = false;
String queued[QUEUE_MAX];
int queueLen = 0;
volatile bool stopFlag = false;

void pollSerial() {
  while (Serial.available()) {
    char c = Serial.read();
    if (c != '\n') {
      if (rxLine.length() < MAX_LINE) rxLine += c;
      else rxOverflow = true;
      continue;
    }
    String line = rxLine;
    bool tooLong = rxOverflow;
    rxLine = "";
    rxOverflow = false;
    line.trim();
    if (tooLong) { sendError("", "message too long"); continue; }
    if (!line.length()) continue;

    JsonDocument d;
    if (deserializeJson(d, line)) { sendError("", "not valid JSON"); continue; }
    if (d["msg_type"] == "stop") {
      stopFlag = true;   // acts at once, and drops everything waiting
      queueLen = 0;
      continue;
    }
    if (queueLen < QUEUE_MAX) queued[queueLen++] = line;
    else sendError(d["msg_type"] | "", "busy: queue full");
  }
}

// ---------- motion ----------

// Wait while still listening for stop. Returns false if stopped.
bool waitMs(uint32_t ms, bool allowStop = true) {
  uint32_t t0 = millis();
  do {
    pollSerial();
    if (allowStop && stopFlag) return false;
    delay(2);
  } while (millis() - t0 < ms);
  return true;
}

// Move servos together at the configured speed; all finish at the same time.
bool moveServos(const int *ids, const float *targets, int n, bool allowStop = true) {
  float start[SERVO_COUNT];
  float longest = 0;
  for (int i = 0; i < n; i++) {
    start[i] = posUs[ids[i]];
    longest = max(longest, fabsf(targets[i] - start[i]));
  }
  int steps = max(1, (int)ceilf(longest / cfg.speedUsPerSec * PWM_HZ));
  for (int s = 1; s <= steps; s++) {
    for (int i = 0; i < n; i++) writeUs(ids[i], start[i] + (targets[i] - start[i]) * s / steps);
    if (!waitMs(1000 / PWM_HZ, allowStop)) return false;
  }
  return true;
}

bool moveLifts(bool down, bool allowStop = true) {
  int ids[2] = { LIFT_A, LIFT_B };
  float to[2];
  for (int i = 0; i < 2; i++) to[i] = down ? cfg.servo[ids[i]].workUs : cfg.servo[ids[i]].homeUs;
  return moveServos(ids, to, 2, allowStop);
}

bool within(const ServoCfg &s, float us) { return us >= s.minUs && us <= s.maxUs; }

// 5-bar inverse kinematics (report section 9): deck point -> pulses for one arm.
bool solveArm(int arm, float x, float y, float out[2], String &err) {
  const ArmGeom &g = cfg.arm[arm];
  float r = -g.rotDeg * DEG_TO_RAD;
  float dx = x - g.baseX, dy = y - g.baseY;
  float lx = dx * cosf(r) - dy * sinf(r);
  float ly = dx * sinf(r) + dy * cosf(r);

  float a = cfg.L0 / 2 + lx, b = cfg.L0 / 2 - lx;
  float da = hypotf(a, ly), db = hypotf(b, ly);
  if (da < 0.01f || db < 0.01f) { err = "target on a crank axis"; return false; }
  float c1 = (cfg.L1 * cfg.L1 + da * da - cfg.L2 * cfg.L2) / (2 * cfg.L1 * da);
  float c2 = (cfg.L1 * cfg.L1 + db * db - cfg.L2 * cfg.L2) / (2 * cfg.L1 * db);
  if (fabsf(c1) > 1 || fabsf(c2) > 1) { err = String("arm ") + arm + ": target out of reach"; return false; }

  float th[2] = {
    (atan2f(ly, a) + acosf(c1)) * (float)RAD_TO_DEG,
    ((float)PI - atan2f(ly, b) - acosf(c2)) * (float)RAD_TO_DEG
  };
  for (int j = 0; j < 2; j++) {
    const ServoCfg &s = cfg.servo[arm * 2 + j];
    out[j] = s.homeUs + s.dir * (th[j] - s.zeroDeg) * s.usPerDeg;
    if (!within(s, out[j])) { err = String(SERVO_NAMES[arm * 2 + j]) + ": target past servo limit"; return false; }
  }
  return true;
}

// Everything a real run needs. Returns an empty string when ready.
String notReady() {
  if (!cfg.calibrated) return "not calibrated";
  for (int i = 0; i < SERVO_COUNT; i++) {
    const ServoCfg &s = cfg.servo[i];
    if (s.pin < 0) return String(SERVO_NAMES[i]) + ": pin not set";
    if (!within(s, s.homeUs)) return String(SERVO_NAMES[i]) + ": home past limit";
    if (i >= LIFT_A && !within(s, s.workUs)) return String(SERVO_NAMES[i]) + ": work position past limit";
  }
  for (int i = 0; i < 2; i++) if (cfg.probePin[i] < 0) return "probe pins not set";
  if (cfg.L0 <= 0 || cfg.L1 <= 0 || cfg.L2 <= 0) return "link lengths not set";
  return "";
}

// ---------- commands ----------

bool boardHeld = false;

void handleStop() {
  // probes up first, so a tip is never dragged; other servos hold where they are
  if (attached[LIFT_A] && attached[LIFT_B] && cfg.calibrated) moveLifts(false, false);
  if (cfg.probePin[0] >= 0) pinMode(cfg.probePin[0], INPUT);
  if (cfg.probePin[1] >= 0) pinMode(cfg.probePin[1], INPUT);
  stopFlag = false;
  JsonDocument d;
  d["msg_type"] = "stopped";
  sendJson(d);
}

void handleHello() {
  JsonDocument d;
  d["msg_type"] = "hello";
  d["fw"] = FW_VERSION;
  d["board"] = ESP.getChipModel();
  String why = notReady();
  d["ready"] = why.length() == 0;
  if (why.length()) d["reason"] = why;
  sendJson(d);
}

void handleClamp(JsonDocument &m) {
  String action = m["action"] | "";
  if (action != "open" && action != "close") { sendError("clamp", "action must be open or close"); return; }
  String why = notReady();
  if (why.length()) {
    sendClamp("not_firm", why.c_str());
    return;
  }
  bool closing = action == "close";
  // lifts go up before anything else is powered
  for (int id : { LIFT_A, LIFT_B, ARM_A_L, ARM_A_R, ARM_B_L, ARM_B_R, CLAMP_1, CLAMP_2 }) {
    if (attached[id]) continue;
    if (!attachServo(id, cfg.servo[id].homeUs)) { sendClamp("not_firm", "PWM setup failed"); return; }
    if (!waitMs(400)) return;
  }
  if (!moveLifts(false)) return;
  if (!closing) {
    int arms[4] = { ARM_A_L, ARM_A_R, ARM_B_L, ARM_B_R };
    float home[4];
    for (int i = 0; i < 4; i++) home[i] = cfg.servo[arms[i]].homeUs;
    if (!moveServos(arms, home, 4)) return;
  }
  boardHeld = false;
  sendClamp(closing ? "closing" : "opening");
  int ids[2] = { CLAMP_1, CLAMP_2 };
  float to[2];
  for (int i = 0; i < 2; i++) to[i] = closing ? cfg.servo[ids[i]].workUs : cfg.servo[ids[i]].homeUs;
  if (!moveServos(ids, to, 2) || !waitMs(cfg.settleMs)) return;
  boardHeld = closing;
  sendClamp(closing ? "firm" : "open");
}

// Average the reading on rx, with a pull-down so an open circuit reads near 0 V.
float readRx(int rx, int &raw) {
  uint32_t mv = 0, sum = 0;
  analogRead(rx);               // first read sets the pin up, which clears its pulls
  gpio_pulldown_en((gpio_num_t)rx);
  delay(5);
  for (int i = 0; i < 16; i++) { sum += analogRead(rx); mv += analogReadMilliVolts(rx); }
  raw = sum / 16;
  return mv / 16000.0f;
}

void measure(int txArm, float &low, float &high, int &raw) {
  int tx = cfg.probePin[txArm], rx = cfg.probePin[1 - txArm];
  int rawLow;
  pinMode(tx, OUTPUT);
  digitalWrite(tx, LOW);
  low = readRx(rx, rawLow);
  digitalWrite(tx, HIGH);
  high = readRx(rx, raw);
  digitalWrite(tx, LOW);
  pinMode(tx, INPUT);
}

void sendMeasurement(const char *type, int job, float low, float high, int raw) {
  JsonDocument d;
  d["msg_type"] = type;
  if (job >= 0) { d["job_id"] = job; d["status"] = "done"; }
  JsonObject r = d["result"].to<JsonObject>();
  r["adc_raw"] = raw;
  r["adc_voltage"] = roundf(high * 1000) / 1000;
  r["baseline_voltage"] = roundf(low * 1000) / 1000;
  sendJson(d);
}

void handleRunTest(JsonDocument &m) {
  int job = m["job_id"] | 0;
  String why = notReady();
  if (why.length()) { sendTestError(job, why); return; }
  if (!boardHeld) { sendTestError(job, "board not clamped"); return; }

  float x[2], y[2];
  bool have[2] = { false, false };
  for (JsonObject a : m["arms"].as<JsonArray>()) {
    int id = a["arm_id"] | -1;
    if (id < 0 || id > 1 || !a["x"].is<float>() || !a["y"].is<float>()) continue;
    x[id] = a["x"]; y[id] = a["y"]; have[id] = true;
  }
  if (!have[0] || !have[1]) { sendTestError(job, "need x and y for arm 0 and arm 1"); return; }
  if (hypotf(x[0] - x[1], y[0] - y[1]) < cfg.minTipMm) { sendTestError(job, "probe tips too close"); return; }
  int tx = m["test_params"]["tx_arm_id"] | 0;
  if (tx != 0 && tx != 1) { sendTestError(job, "bad tx_arm_id"); return; }

  float pulses[4];
  String err;
  if (!solveArm(0, x[0], y[0], pulses, err) || !solveArm(1, x[1], y[1], pulses + 2, err)) {
    sendTestError(job, err);
    return;
  }

  if (!moveLifts(false)) return;
  sendProbe(job, "moving");
  int arms[4] = { ARM_A_L, ARM_A_R, ARM_B_L, ARM_B_R };
  if (!moveServos(arms, pulses, 4) || !waitMs(cfg.settleMs)) return;
  if (!moveLifts(true) || !waitMs(cfg.settleMs)) return;
  sendProbe(job, "lowered");

  float low, high;
  int raw;
  measure(tx, low, high, raw);
  if (!moveLifts(false)) return;
  sendProbe(job, "raised");
  sendMeasurement("test_result", job, low, high, raw);
}

// Bench commands ------------------------------------------------------------

int servoByName(const char *name) {
  for (int i = 0; name && i < SERVO_COUNT; i++) if (!strcmp(name, SERVO_NAMES[i])) return i;
  return -1;
}

// {"msg_type":"servo_move","servo":"lift_a","us":1500,"attach":true}
void handleServoMove(JsonDocument &m) {
  int id = servoByName(m["servo"] | "");
  if (id < 0) { sendError("servo_move", "unknown servo"); return; }
  const ServoCfg &s = cfg.servo[id];
  if (s.pin < 0) { sendError("servo_move", "pin not set"); return; }
  if (!m["us"].is<int>()) { sendError("servo_move", "us missing"); return; }
  int us = m["us"];
  if (!within(s, us)) { sendError("servo_move", String("outside limits ") + s.minUs + "-" + s.maxUs); return; }
  if (!attached[id]) {
    if (!(m["attach"] | false)) { sendError("servo_move", "first move jumps at full speed: send attach:true"); return; }
    if (!attachServo(id, us)) { sendError("servo_move", "PWM setup failed"); return; }
  } else {
    int ids[1] = { id };
    float to[1] = { (float)us };
    if (!moveServos(ids, to, 1)) return;
  }
  JsonDocument d;
  d["msg_type"] = "servo_status";
  d["servo"] = SERVO_NAMES[id];
  d["us"] = us;
  sendJson(d);
}

void handleServoOff() {
  for (int i = 0; i < SERVO_COUNT; i++) detachServo(i);
  boardHeld = false;
  JsonDocument d;
  d["msg_type"] = "servos_off";
  sendJson(d);
}

void handleConfigGet() {
  JsonDocument d;
  d["msg_type"] = "config";
  JsonObject sv = d["servos"].to<JsonObject>();
  for (int i = 0; i < SERVO_COUNT; i++) {
    const ServoCfg &s = cfg.servo[i];
    JsonObject o = sv[SERVO_NAMES[i]].to<JsonObject>();
    o["pin"] = s.pin;
    o["min_us"] = s.minUs;
    o["max_us"] = s.maxUs;
    o["home_us"] = s.homeUs;
    o["work_us"] = s.workUs;
    o["dir"] = s.dir;
    o["zero_deg"] = s.zeroDeg;
    o["us_per_deg"] = s.usPerDeg;
    o["attached"] = attached[i];
  }
  JsonArray arms = d["arms"].to<JsonArray>();
  for (int i = 0; i < 2; i++) {
    JsonObject o = arms.add<JsonObject>();
    o["base_x"] = cfg.arm[i].baseX;
    o["base_y"] = cfg.arm[i].baseY;
    o["rot_deg"] = cfg.arm[i].rotDeg;
  }
  d["l0"] = cfg.L0;
  d["l1"] = cfg.L1;
  d["l2"] = cfg.L2;
  d["min_tip_mm"] = cfg.minTipMm;
  d["speed_us_s"] = cfg.speedUsPerSec;
  d["settle_ms"] = cfg.settleMs;
  d["probe_a_pin"] = cfg.probePin[0];
  d["probe_b_pin"] = cfg.probePin[1];
  d["calibrated"] = cfg.calibrated;
  sendJson(d);
}

// GPIO12/13 are USB and 24-30 are the flash chip: driving those would drop the link or crash.
bool usablePin(int p) { return p >= 0 && p <= 23 && p != 12 && p != 13; }

String checkConfig(const Config &c) {
  int pins[SERVO_COUNT + 2];
  for (int i = 0; i < SERVO_COUNT; i++) {
    const ServoCfg &s = c.servo[i];
    pins[i] = s.pin;
    if (s.minUs < 500 || s.maxUs > 2500 || s.minUs >= s.maxUs) return String(SERVO_NAMES[i]) + ": limits must be within 500-2500";
    if (s.dir != 1 && s.dir != -1) return String(SERVO_NAMES[i]) + ": dir must be 1 or -1";
  }
  for (int i = 0; i < 2; i++) {
    pins[SERVO_COUNT + i] = c.probePin[i];
    if (c.probePin[i] > 6) return "probe pins must be GPIO0-6 (ADC)";
  }
  for (int i = 0; i < SERVO_COUNT + 2; i++) {
    if (pins[i] == -1) continue;
    if (!usablePin(pins[i])) return String("GPIO") + pins[i] + " cannot be used";
    for (int j = 0; j < i; j++) if (pins[j] == pins[i]) return String("GPIO") + pins[i] + " used twice";
  }
  if (c.speedUsPerSec < 20 || c.speedUsPerSec > 3000) return "speed_us_s must be 20-3000";
  if (c.settleMs < 0 || c.settleMs > 5000) return "settle_ms must be 0-5000";
  return "";
}

// {"msg_type":"config_set","servos":{"lift_a":{"pin":18}},"l1":70,...}: only the given fields change
void handleConfigSet(JsonDocument &m) {
  Config c = cfg;
  for (JsonPair kv : m["servos"].as<JsonObject>()) {
    int id = servoByName(kv.key().c_str());
    if (id < 0) { sendError("config_set", String("unknown servo ") + kv.key().c_str()); return; }
    JsonObject o = kv.value().as<JsonObject>();
    ServoCfg &s = c.servo[id];
    s.pin = o["pin"] | s.pin;
    s.minUs = o["min_us"] | s.minUs;
    s.maxUs = o["max_us"] | s.maxUs;
    s.homeUs = o["home_us"] | s.homeUs;
    s.workUs = o["work_us"] | s.workUs;
    s.dir = o["dir"] | s.dir;
    s.zeroDeg = o["zero_deg"] | s.zeroDeg;
    s.usPerDeg = o["us_per_deg"] | s.usPerDeg;
  }
  for (int i = 0; i < 2; i++) {
    JsonVariant o = m["arms"][i];
    c.arm[i].baseX = o["base_x"] | c.arm[i].baseX;
    c.arm[i].baseY = o["base_y"] | c.arm[i].baseY;
    c.arm[i].rotDeg = o["rot_deg"] | c.arm[i].rotDeg;
  }
  c.L0 = m["l0"] | c.L0;
  c.L1 = m["l1"] | c.L1;
  c.L2 = m["l2"] | c.L2;
  c.minTipMm = m["min_tip_mm"] | c.minTipMm;
  c.speedUsPerSec = m["speed_us_s"] | c.speedUsPerSec;
  c.settleMs = m["settle_ms"] | c.settleMs;
  c.probePin[0] = m["probe_a_pin"] | c.probePin[0];
  c.probePin[1] = m["probe_b_pin"] | c.probePin[1];
  c.calibrated = m["calibrated"] | c.calibrated;

  String err = checkConfig(c);
  if (err.length()) { sendError("config_set", err); return; }
  for (int i = 0; i < SERVO_COUNT; i++) if (c.servo[i].pin != cfg.servo[i].pin) detachServo(i);
  cfg = c;
  if (!saveConfig()) { sendError("config_set", "could not save to flash"); return; }
  handleConfigGet();
}

void handleMeasure(JsonDocument &m) {
  if (cfg.probePin[0] < 0 || cfg.probePin[1] < 0) { sendError("measure", "probe pins not set"); return; }
  int tx = m["tx_arm_id"] | 0;
  if (tx != 0 && tx != 1) { sendError("measure", "bad tx_arm_id"); return; }
  float low, high;
  int raw;
  measure(tx, low, high, raw);
  sendMeasurement("measurement", -1, low, high, raw);
}

void dispatch(const String &line) {
  JsonDocument m;
  if (deserializeJson(m, line)) return;  // already checked in pollSerial
  String t = m["msg_type"] | "";
  if (t == "hello") handleHello();
  else if (t == "clamp") handleClamp(m);
  else if (t == "run_test") handleRunTest(m);
  else if (t == "servo_move") handleServoMove(m);
  else if (t == "servos_off") handleServoOff();
  else if (t == "measure") handleMeasure(m);
  else if (t == "config_get") handleConfigGet();
  else if (t == "config_set") handleConfigSet(m);
  else if (t.startsWith("wifi_")) wifiSetupHandle(m);
  else sendError(t, "unknown msg_type");
}

void setup() {
  Serial.setRxBufferSize(2048);
  Serial.begin(115200);
  analogReadResolution(12);
  analogSetAttenuation(ADC_11db);  // the 12 dB setting: reads up to about 3.3 V
  loadConfig();
  wifiSetupBegin();
}

void loop() {
  pollSerial();
  if (stopFlag) handleStop();
  if (queueLen) {
    String line = queued[0];
    for (int i = 1; i < queueLen; i++) queued[i - 1] = queued[i];
    queueLen--;
    dispatch(line);
  }
  wifiSetupLoop();
  delay(1);
}
