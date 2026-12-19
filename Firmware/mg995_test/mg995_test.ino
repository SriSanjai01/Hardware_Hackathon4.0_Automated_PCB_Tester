// Test for two MG995 servos on GPIO18 and GPIO19 (ESP32-C6). No library needed.
// Tools > Board: ESP32C6 Dev Module    Tools > USB CDC On Boot: Enabled
// Serial Monitor: 115200 baud. Type a letter and press Enter (or Send):
//   a = turn on servo GPIO18 (jumps to the middle)    b = turn on servo GPIO19
//   + = move the selected servo 5 degrees             - = move it 5 degrees back
//   c = back to the middle                            x = both servos OFF
//
// Nothing moves until you type a or b. Remove the crank links before testing.

const int PINS[2] = { 18, 19 };
const int MIN_US = 1000, MID_US = 1500, MAX_US = 2000;  // about 45 degrees each side
const int STEP_US = 55;                                 // about 5 degrees

bool on[2] = { false, false };
int pos[2] = { MID_US, MID_US };
int sel = -1;  // selected servo, -1 = none

void writeUs(int i, int us) {
  ledcWrite(PINS[i], (uint32_t)us * 16384 / 20000);  // 14-bit, 50 Hz (20000 us)
  pos[i] = us;
}

void moveTo(int i, int target) {
  target = constrain(target, MIN_US, MAX_US);
  while (pos[i] != target) {
    int d = constrain(target - pos[i], -6, 6);  // slow: 6 us every 20 ms
    writeUs(i, pos[i] + d);
    delay(20);
  }
  Serial.printf("GPIO%d at %d us\n", PINS[i], pos[i]);
}

void turnOn(int i) {
  sel = i;
  if (!on[i]) {
    if (!ledcAttach(PINS[i], 50, 14)) {
      Serial.printf("GPIO%d: PWM setup failed\n", PINS[i]);
      sel = -1;
      return;
    }
    on[i] = true;
    writeUs(i, MID_US);
  }
  Serial.printf("GPIO%d is ON and selected, at %d us. Use + or -\n", PINS[i], pos[i]);
}

void allOff() {
  for (int i = 0; i < 2; i++) {
    if (on[i]) ledcDetach(PINS[i]);
    on[i] = false;
  }
  sel = -1;
  Serial.println("Both servos OFF");
}

void help() {
  Serial.println("a = GPIO18 on, b = GPIO19 on, + / - = move 5 deg, c = middle, x = off");
}

void setup() {
  Serial.begin(115200);
  delay(1500);
  help();
}

void loop() {
  if (!Serial.available()) return;
  char k = Serial.read();
  if (k == '\r' || k == '\n' || k == ' ') return;
  if (k == 'a') turnOn(0);
  else if (k == 'b') turnOn(1);
  else if (k == 'x') allOff();
  else if (k == '+' || k == '-' || k == 'c') {
    if (sel < 0) Serial.println("Type a or b first");
    else if (k == 'c') moveTo(sel, MID_US);
    else moveTo(sel, pos[sel] + (k == '+' ? STEP_US : -STEP_US));
  } else help();
}
