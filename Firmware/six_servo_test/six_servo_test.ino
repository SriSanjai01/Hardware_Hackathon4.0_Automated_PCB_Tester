// NETTRACE: six-servo control (4 x MG995 arm, 2 x MG90S probe lift)
// Arduino-ESP32 core 3.x, LEDC only, no libraries. Serial Monitor: 115200, "New Line".
//
// No motor is driven at boot. A servo cannot report its position, so the FIRST "on" makes it
// jump to the given angle at full speed. Give the angle nearest its real position: on 1 80
//
// ! or stop       EMERGENCY STOP: cuts the signal to all six servos ("!" needs no Enter)
// reset           clear the emergency stop
// on 1 [angle]    enable arm servo 1-4            off 1       disable it
// on p [angle]    enable both probe servos        off p       disable both
// s 1 95          move arm servo 1 to 95 deg      n 1         servo 1 to neutral
// up / down       both probes up / down           p 45        both probes to 45 deg
// test            full sequence A + B             t 1         test arm servo 1 only
// limit 1 60 120  angle limits (1-4 or p)         speed 20    ms per degree (5-200)
// init 1 80       test sequence start angle       target 1 100   test sequence target angle
// upangle 90      probe UP angle                  downangle 0    probe DOWN angle
// status          show everything                 help        show commands

// ---------- pins ----------
#define SERVO1 18
#define SERVO2 19
#define SERVO3 20
#define SERVO4 21
#define PROBE_SERVO1 22
#define PROBE_SERVO2 23

// ---------- PWM (tested configuration) ----------
const int PWM_FREQ = 50;
const int PWM_RES = 14;
const int MIN_PULSE = 1000;
const int MAX_PULSE = 2000;
const int NEUTRAL = 90;

// ---------- servos: index 0-3 = arm servos 1-4, 4-5 = probe servos ----------
const int SERVO_COUNT = 6;
const int ARM_COUNT = 4;
const int PROBE_A = 4;
const int PROBE_B = 5;
const int PINS[SERVO_COUNT] = { SERVO1, SERVO2, SERVO3, SERVO4, PROBE_SERVO1, PROBE_SERVO2 };

// ---------- configurable positions (degrees) ----------
// Arm limits are narrow on purpose. Widen them only after checking each mechanism.
int minAngle[SERVO_COUNT] = { 60, 60, 60, 60, 0, 0 };
int maxAngle[SERVO_COUNT] = { 120, 120, 120, 120, 90, 90 };
int neutralAngle[ARM_COUNT] = { NEUTRAL, NEUTRAL, NEUTRAL, NEUTRAL };
int initialAngle[ARM_COUNT] = { 80, 80, 80, 80 };
int testAngle[ARM_COUNT] = { 100, 100, 100, 100 };
int probeUpAngle = 90;
int probeDownAngle = 0;
int stepDelayMs = 20;      // time per degree: larger = slower
int testPauseMs = 1000;

// IK-based PCB positioning stays disabled until calibration is completed.
const bool IK_POSITIONING_ENABLED = false;

// ---------- state ----------
bool enabled[SERVO_COUNT] = {};
bool positionKnown[SERVO_COUNT] = {};
int currentAngle[SERVO_COUNT] = {};
int targetAngle[SERVO_COUNT] = {};
bool emergencyStopped = false;
bool testRunning = false;
unsigned long lastStepMs = 0;
String rxLine;

// ---------- PWM output ----------

int angleToDuty(int angle) {
  int pulse = map(angle, 0, 180, MIN_PULSE, MAX_PULSE);
  return (pulse * 16383L) / 20000;
}

void setServo(int pin, int angle) {
  ledcWrite(pin, angleToDuty(constrain(angle, 0, 180)));
}

void printName(int i) {
  if (i < ARM_COUNT) Serial.printf("Servo %d (GPIO%d)", i + 1, PINS[i]);
  else Serial.printf("Probe servo %d (GPIO%d)", i - ARM_COUNT + 1, PINS[i]);
}

bool withinLimits(int i, int angle) {
  if (angle >= minAngle[i] && angle <= maxAngle[i]) return true;
  printName(i);
  Serial.printf(": %d is outside its limits %d-%d\n", angle, minAngle[i], maxAngle[i]);
  return false;
}

// ---------- enable / disable ----------

void disableServo(int i) {
  if (!enabled[i]) return;
  ledcDetach(PINS[i]);
  pinMode(PINS[i], OUTPUT);
  digitalWrite(PINS[i], LOW);
  enabled[i] = false;
  targetAngle[i] = currentAngle[i];
}

bool enableServo(int i, int angle) {
  if (emergencyStopped) {
    Serial.println("Emergency stop is active: type reset first");
    return false;
  }
  if (enabled[i]) {
    printName(i);
    Serial.println(" is already on");
    return true;
  }
  if (!withinLimits(i, angle)) return false;
  if (!ledcAttach(PINS[i], PWM_FREQ, PWM_RES)) {
    printName(i);
    Serial.println(": PWM setup failed");
    return false;
  }
  currentAngle[i] = angle;
  targetAngle[i] = angle;
  positionKnown[i] = true;
  enabled[i] = true;
  setServo(PINS[i], angle);
  printName(i);
  Serial.printf(" ON at %d\n", angle);
  return true;
}

bool enableProbes(int angle) {
  if (enableServo(PROBE_A, angle) && enableServo(PROBE_B, angle)) return true;
  disableServo(PROBE_A);
  disableServo(PROBE_B);
  return false;
}

void emergencyStop() {
  for (int i = 0; i < SERVO_COUNT; i++) disableServo(i);
  emergencyStopped = true;
  testRunning = false;
  Serial.println("EMERGENCY STOP: all servo signals off. Type reset, then on ...");
}

// ---------- gradual movement ----------

// Moves every enabled servo one degree toward its own target, so each runs independently.
void updateServos() {
  if (emergencyStopped || millis() - lastStepMs < (unsigned long)stepDelayMs) return;
  lastStepMs = millis();
  for (int i = 0; i < SERVO_COUNT; i++) {
    if (!enabled[i] || currentAngle[i] == targetAngle[i]) continue;
    currentAngle[i] += targetAngle[i] > currentAngle[i] ? 1 : -1;
    setServo(PINS[i], currentAngle[i]);
    if (currentAngle[i] == targetAngle[i]) {
      printName(i);
      Serial.printf(" reached %d\n", currentAngle[i]);
    }
  }
}

bool canMove(int i, int angle) {
  if (emergencyStopped) {
    Serial.println("Emergency stop is active: type reset first");
    return false;
  }
  if (!enabled[i]) {
    printName(i);
    Serial.println(" is off: use the on command first");
    return false;
  }
  return withinLimits(i, angle);
}

bool moveArmServo(int i, int angle) {
  if (!canMove(i, angle)) return false;
  targetAngle[i] = angle;
  return true;
}

bool moveServo1(int angle) { return moveArmServo(0, angle); }
bool moveServo2(int angle) { return moveArmServo(1, angle); }
bool moveServo3(int angle) { return moveArmServo(2, angle); }
bool moveServo4(int angle) { return moveArmServo(3, angle); }

bool moveServoByNumber(int number, int angle) {
  switch (number) {
    case 1: return moveServo1(angle);
    case 2: return moveServo2(angle);
    case 3: return moveServo3(angle);
    case 4: return moveServo4(angle);
  }
  return false;
}

bool neutralServo(int number) {
  return moveServoByNumber(number, neutralAngle[number - 1]);
}

// Both probes always get the same target and step in the same update.
bool moveProbeServos(int angle) {
  if (!canMove(PROBE_A, angle) || !canMove(PROBE_B, angle)) return false;
  targetAngle[PROBE_A] = angle;
  targetAngle[PROBE_B] = angle;
  return true;
}

bool probeUp() { return moveProbeServos(probeUpAngle); }
bool probeDown() { return moveProbeServos(probeDownAngle); }

// ---------- test sequence ----------

// These keep reading serial, so an emergency stop works at any moment.
bool waitForServos() {
  for (;;) {
    pollSerial();
    if (emergencyStopped) return false;
    updateServos();
    bool moving = false;
    for (int i = 0; i < SERVO_COUNT; i++) moving |= enabled[i] && currentAngle[i] != targetAngle[i];
    if (!moving) return true;
    delay(1);
  }
}

bool waitMs(unsigned long ms) {
  unsigned long start = millis();
  while (millis() - start < ms) {
    pollSerial();
    if (emergencyStopped) return false;
    updateServos();
    delay(1);
  }
  return true;
}

bool testStep(int number, int angle) {
  return moveServoByNumber(number, angle) && waitForServos() && waitMs(testPauseMs);
}

bool testArmServo(int number) {
  int i = number - 1;
  Serial.printf("Testing servo %d: initial, test, neutral\n", number);
  return testStep(number, initialAngle[i]) &&
         testStep(number, testAngle[i]) &&
         testStep(number, neutralAngle[i]);
}

bool testProbes() {
  Serial.println("Testing probes: up, then down");
  return probeUp() && waitForServos() && waitMs(testPauseMs) &&
         probeDown() && waitForServos() && waitMs(testPauseMs);
}

// number 1-4 = that arm servo only, 0 = full sequence
void runTest(int number) {
  if (number == 0) {
    for (int i = 0; i < SERVO_COUNT; i++) {
      if (enabled[i]) continue;
      printName(i);
      Serial.println(" is off: turn on all six servos before the full test");
      return;
    }
  }
  testRunning = true;
  bool ok = true;
  if (number) ok = testArmServo(number);
  else {
    for (int n = 1; ok && n <= ARM_COUNT; n++) ok = testArmServo(n);
    ok = ok && testProbes();
  }
  testRunning = false;
  Serial.println(ok ? "Test finished" : "Test ended early");
}

// ---------- serial commands ----------

void printHelp() {
  Serial.println("! or stop | reset | status | help");
  Serial.println("on 1-4 [angle] | on p [angle] | off 1-4 | off p");
  Serial.println("s 1-4 angle | n 1-4 | up | down | p angle");
  Serial.println("test | t 1-4");
  Serial.println("limit 1-4|p min max | speed ms | init 1-4 angle | target 1-4 angle | upangle a | downangle a");
}

void printStatus() {
  Serial.printf("Emergency stop: %s  IK positioning: %s  Speed: %d ms/deg\n",
                emergencyStopped ? "ACTIVE" : "clear",
                IK_POSITIONING_ENABLED ? "enabled" : "disabled (not calibrated)", stepDelayMs);
  for (int i = 0; i < SERVO_COUNT; i++) {
    printName(i);
    Serial.printf(": %s", enabled[i] ? "ON" : "off");
    if (positionKnown[i]) Serial.printf("  angle %d", currentAngle[i]);
    else Serial.print("  angle unknown");
    Serial.printf("  limits %d-%d", minAngle[i], maxAngle[i]);
    if (i < ARM_COUNT) Serial.printf("  initial %d  test %d  neutral %d", initialAngle[i], testAngle[i], neutralAngle[i]);
    Serial.println();
  }
  Serial.printf("Probe up %d, down %d\n", probeUpAngle, probeDownAngle);
}

void setLimits(int first, int last, int low, int high) {
  if (low < 0 || high > 180 || low >= high) {
    Serial.println("Limits must be 0-180, with min below max");
    return;
  }
  for (int i = first; i <= last; i++) {
    if (enabled[i] && (min(currentAngle[i], targetAngle[i]) < low || max(currentAngle[i], targetAngle[i]) > high)) {
      printName(i);
      Serial.println(" is outside those limits now: move it first");
      return;
    }
  }
  for (int i = first; i <= last; i++) {
    minAngle[i] = low;
    maxAngle[i] = high;
  }
  Serial.println("Limits set");
}

void handleLine(const String &line) {
  char cmd[12] = "", who[8] = "";
  int a = 0, b = 0;
  int words = sscanf(line.c_str(), "%11s %7s %d %d", cmd, who, &a, &b);
  if (words < 1) return;
  String c = cmd;
  c.toLowerCase();

  if (c == "stop") { emergencyStop(); return; }
  if (testRunning) { Serial.println("Test running: only stop or ! is accepted"); return; }

  bool isProbe = !strcmp(who, "p") || !strcmp(who, "P");
  int n = (strlen(who) == 1 && who[0] >= '1' && who[0] <= '4') ? who[0] - '0' : 0;
  char *end = who;
  long value = strtol(who, &end, 10);
  bool hasValue = words >= 2 && end != who && *end == '\0';

  if (c == "help") printHelp();
  else if (c == "status") printStatus();
  else if (c == "reset") {
    emergencyStopped = false;
    Serial.println("Emergency stop cleared. All servos are still off");
  }
  else if (c == "on" && n) {
    int i = n - 1;
    enableServo(i, words >= 3 ? a : positionKnown[i] ? currentAngle[i] : neutralAngle[i]);
  }
  else if (c == "on" && isProbe) {
    enableProbes(words >= 3 ? a : positionKnown[PROBE_A] ? currentAngle[PROBE_A] : probeUpAngle);
  }
  else if (c == "off" && n) { disableServo(n - 1); Serial.printf("Servo %d off\n", n); }
  else if (c == "off" && isProbe) {
    disableServo(PROBE_A);
    disableServo(PROBE_B);
    Serial.println("Probe servos off");
  }
  else if (c == "s" && n && words >= 3) moveServoByNumber(n, a);
  else if (c == "n" && n) neutralServo(n);
  else if (c == "up") probeUp();
  else if (c == "down") probeDown();
  else if (c == "p" && hasValue) moveProbeServos(value);
  else if (c == "test") runTest(0);
  else if (c == "t" && n) runTest(n);
  else if (c == "limit" && words == 4 && n) setLimits(n - 1, n - 1, a, b);
  else if (c == "limit" && words == 4 && isProbe) setLimits(PROBE_A, PROBE_B, a, b);
  else if (c == "speed" && hasValue && value >= 5 && value <= 200) {
    stepDelayMs = value;
    Serial.printf("Speed: %d ms per degree\n", stepDelayMs);
  }
  else if ((c == "init" || c == "target") && n && words >= 3) {
    if (!withinLimits(n - 1, a)) return;
    (c == "init" ? initialAngle : testAngle)[n - 1] = a;
    Serial.printf("Servo %d %s angle: %d\n", n, cmd, a);
  }
  else if ((c == "upangle" || c == "downangle") && hasValue) {
    if (!withinLimits(PROBE_A, value)) return;
    (c == "upangle" ? probeUpAngle : probeDownAngle) = value;
    Serial.printf("Probe up %d, down %d\n", probeUpAngle, probeDownAngle);
  }
  else Serial.println("Command not understood: type help");
}

void pollSerial() {
  while (Serial.available()) {
    char ch = Serial.read();
    if (ch == '!') {
      rxLine = "";
      emergencyStop();
    } else if (ch == '\n' || ch == '\r') {
      String line = rxLine;
      rxLine = "";
      line.trim();
      if (line.length()) handleLine(line);
    } else if (rxLine.length() < 60) {
      rxLine += ch;
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  Serial.println("NETTRACE six-servo control. All servos are OFF");
  printHelp();
}

void loop() {
  pollSerial();
  updateServos();
  delay(1);
}
