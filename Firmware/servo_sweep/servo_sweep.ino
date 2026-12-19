// One MG995 on GPIO18: moves back and forth by itself. No library needed.
// WARNING: starts moving 3 seconds after power-up. Remove the crank link first.

const int SERVO_PIN = 18;  // change to 19 to test the other motor

void setAngle(int deg) {
  int us = map(deg, 0, 180, 500, 2500);
  ledcWrite(SERVO_PIN, (uint32_t)us * 16384 / 20000);  // 14-bit, 50 Hz
}

void setup() {
  delay(3000);
  ledcAttach(SERVO_PIN, 50, 14);
  setAngle(90);
  delay(1000);
}

void loop() {
  for (int a = 60; a <= 120; a++) { setAngle(a); delay(20); }
  delay(500);
  for (int a = 120; a >= 60; a--) { setAngle(a); delay(20); }
  delay(500);
}
