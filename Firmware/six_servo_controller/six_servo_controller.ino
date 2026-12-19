#include <Arduino.h>

// =====================================================
// NETTRACE - SIX SERVO TEST CONTROLLER
// Arduino-ESP32 Core 3.x
// =====================================================

// Servo GPIO pins
const uint8_t SERVO_PINS[6] = {
  18,  // MG995 - Arm 1
  19,  // MG995 - Arm 2
  20,  // MG995 - Arm 3
  21,  // MG995 - Arm 4
  22,  // MG90S - Probe 1
  23   // MG90S - Probe 2
};

// PWM configuration
const uint32_t PWM_FREQ = 50;
const uint8_t PWM_RESOLUTION = 14;
const uint32_t PWM_MAX_DUTY = (1UL << PWM_RESOLUTION) - 1;

const int MIN_PULSE_US = 1000;
const int MAX_PULSE_US = 2000;

// Movement configuration
int speedDelay = 20;  // milliseconds per degree

// Servo state
bool servoEnabled[6] = {false, false, false, false, false, false};

int currentAngle[6] = {90, 90, 90, 90, 90, 90};
int targetAngle[6]  = {90, 90, 90, 90, 90, 90};

// Angle limits
int minAngle[6] = {60, 60, 60, 60, 0, 0};
int maxAngle[6] = {120, 120, 120, 120, 90, 90};

// Probe positions
int probeUpAngle = 90;
int probeDownAngle = 0;

// Safety state
bool emergencyStopped = false;

// Movement timing
unsigned long lastMoveTime = 0;

// Serial input
char inputBuffer[64];
uint8_t inputIndex = 0;


// =====================================================
// CONVERT ANGLE TO PWM DUTY
// =====================================================

uint32_t angleToDuty(int angle) {

  angle = constrain(angle, 0, 180);

  int pulseWidth = map(
    angle,
    0,
    180,
    MIN_PULSE_US,
    MAX_PULSE_US
  );

  return (uint32_t)(
    ((uint64_t)pulseWidth * PWM_MAX_DUTY) / 20000
  );
}


// =====================================================
// SEND PWM TO SERVO
// =====================================================

void writeServo(uint8_t index, int angle) {

  if (index >= 6 || !servoEnabled[index]) {
    return;
  }

  angle = constrain(
    angle,
    minAngle[index],
    maxAngle[index]
  );

  ledcWrite(
    SERVO_PINS[index],
    angleToDuty(angle)
  );
}


// =====================================================
// ENABLE ONE SERVO
// =====================================================

bool enableServo(uint8_t index, int startAngle) {

  if (index >= 6) {
    return false;
  }

  if (emergencyStopped) {
    Serial.println("ERROR: Emergency stop is active.");
    return false;
  }

  if (servoEnabled[index]) {
    Serial.println("Already ON. Use s or p to move it.");
    return true;
  }

  startAngle = constrain(
    startAngle,
    minAngle[index],
    maxAngle[index]
  );

  if (!servoEnabled[index]) {

    if (!ledcAttach(
      SERVO_PINS[index],
      PWM_FREQ,
      PWM_RESOLUTION
    )) {
      Serial.print("PWM attach failed on GPIO ");
      Serial.println(SERVO_PINS[index]);
      return false;
    }

    servoEnabled[index] = true;
  }

  // This is the initial commanded position.
  // The servo may physically move to this angle.
  currentAngle[index] = startAngle;
  targetAngle[index] = startAngle;

  writeServo(index, startAngle);

  Serial.print("Servo ");
  Serial.print(index + 1);
  Serial.println(" enabled.");

  return true;
}


// =====================================================
// DISABLE ONE SERVO
// =====================================================

void disableServo(uint8_t index) {

  if (index >= 6) {
    return;
  }

  if (servoEnabled[index]) {

    ledcDetach(SERVO_PINS[index]);

    pinMode(SERVO_PINS[index], OUTPUT);
    digitalWrite(SERVO_PINS[index], LOW);

    servoEnabled[index] = false;

    Serial.print("Servo ");
    Serial.print(index + 1);
    Serial.println(" disabled.");
  }
}


// =====================================================
// EMERGENCY STOP
// =====================================================

void emergencyStop() {

  emergencyStopped = true;

  for (uint8_t i = 0; i < 6; i++) {
    disableServo(i);
  }

  Serial.println("EMERGENCY STOP ACTIVATED.");
  Serial.println("All servo PWM signals disabled.");
}


// =====================================================
// MOVE ONE SERVO
// =====================================================

void moveServo(uint8_t index, int angle) {

  if (index >= 6) {
    return;
  }

  if (!servoEnabled[index]) {
    Serial.println("ERROR: Servo is OFF. Enable it first.");
    return;
  }

  angle = constrain(
    angle,
    minAngle[index],
    maxAngle[index]
  );

  targetAngle[index] = angle;

  Serial.print("Servo ");
  Serial.print(index + 1);
  Serial.print(" target: ");
  Serial.println(angle);
}


// =====================================================
// MOVE BOTH PROBE SERVOS
// =====================================================

void moveProbes(int angle) {

  if (!servoEnabled[4] || !servoEnabled[5]) {
    Serial.println("ERROR: Enable both probe servos first.");
    return;
  }

  angle = constrain(
    angle,
    max(minAngle[4], minAngle[5]),
    min(maxAngle[4], maxAngle[5])
  );

  targetAngle[4] = angle;
  targetAngle[5] = angle;

  Serial.print("Both probes target: ");
  Serial.println(angle);
}


// =====================================================
// UPDATE ALL SERVO MOVEMENTS
// =====================================================

void updateServos() {

  unsigned long now = millis();

  if (now - lastMoveTime < (unsigned long)speedDelay) {
    return;
  }

  lastMoveTime = now;

  for (uint8_t i = 0; i < 6; i++) {

    if (!servoEnabled[i]) {
      continue;
    }

    if (currentAngle[i] < targetAngle[i]) {

      currentAngle[i]++;

      writeServo(i, currentAngle[i]);
    }

    else if (currentAngle[i] > targetAngle[i]) {

      currentAngle[i]--;

      writeServo(i, currentAngle[i]);
    }
  }
}


// =====================================================
// DISPLAY STATUS
// =====================================================

void showStatus() {

  Serial.println("\n========== SERVO STATUS ==========");

  for (uint8_t i = 0; i < 6; i++) {

    Serial.print("Servo ");
    Serial.print(i + 1);

    Serial.print(" | GPIO ");
    Serial.print(SERVO_PINS[i]);

    Serial.print(" | ");

    Serial.print(servoEnabled[i] ? "ON" : "OFF");

    Serial.print(" | Commanded angle: ");
    Serial.println(currentAngle[i]);
  }

  Serial.print("Emergency stop: ");
  Serial.println(emergencyStopped ? "ACTIVE" : "INACTIVE");

  Serial.println("==================================");
}


// =====================================================
// PROCESS SERIAL COMMANDS
// =====================================================

void processCommand(char *command) {

  int servoNumber;
  int angle;
  int value;

  // Emergency stop
  if (
    strcmp(command, "!") == 0 ||
    strcmp(command, "stop") == 0
  ) {
    emergencyStop();
    return;
  }

  // Reset emergency stop
  if (strcmp(command, "reset") == 0) {

    emergencyStopped = false;

    Serial.println("Emergency stop cleared.");
    Serial.println("Servos remain OFF. Enable them manually.");

    return;
  }

  if (emergencyStopped) {
    Serial.println("ERROR: Send reset before other commands.");
    return;
  }

  // Enable one arm servo: on 1 90
  if (sscanf(command, "on %d %d", &servoNumber, &angle) == 2) {

    if (servoNumber >= 1 && servoNumber <= 4) {
      enableServo(servoNumber - 1, angle);
    } else {
      Serial.println("Use arm servo number 1 to 4.");
    }

    return;
  }

  // Enable one arm servo at 90 degrees: on 1
  if (sscanf(command, "on %d", &servoNumber) == 1) {

    if (servoNumber >= 1 && servoNumber <= 4) {
      enableServo(servoNumber - 1, 90);
    } else {
      Serial.println("Use arm servo number 1 to 4.");
    }

    return;
  }

  // Enable both probe servos: on p 90
  if (sscanf(command, "on p %d", &angle) == 1) {

    bool first = enableServo(4, angle);

    if (first) {
      if (!enableServo(5, angle)) {
        disableServo(4);
      }
    }

    return;
  }

  // Enable both probes at 90 degrees: on p
  if (strcmp(command, "on p") == 0) {

    bool first = enableServo(4, 90);

    if (first) {
      if (!enableServo(5, 90)) {
        disableServo(4);
      }
    }

    return;
  }

  // Disable one arm servo: off 1
  if (sscanf(command, "off %d", &servoNumber) == 1) {

    if (servoNumber >= 1 && servoNumber <= 4) {
      disableServo(servoNumber - 1);
    }

    return;
  }

  // Disable both probe servos
  if (strcmp(command, "off p") == 0) {
    disableServo(4);
    disableServo(5);
    return;
  }

  // Move one arm servo: s 1 100
  if (sscanf(command, "s %d %d", &servoNumber, &angle) == 2) {

    if (servoNumber >= 1 && servoNumber <= 4) {
      moveServo(servoNumber - 1, angle);
    } else {
      Serial.println("Use servo number 1 to 4.");
    }

    return;
  }

  // Move both probes: p 45
  if (sscanf(command, "p %d", &angle) == 1) {
    moveProbes(angle);
    return;
  }

  // Probe up
  if (strcmp(command, "up") == 0) {
    moveProbes(probeUpAngle);
    return;
  }

  // Probe down
  if (strcmp(command, "down") == 0) {
    moveProbes(probeDownAngle);
    return;
  }

  // Change movement speed: speed 20
  if (sscanf(command, "speed %d", &value) == 1) {

    speedDelay = constrain(value, 5, 200);

    Serial.print("Movement delay: ");
    Serial.print(speedDelay);
    Serial.println(" ms per degree.");

    return;
  }

  // Change probe up angle
  if (sscanf(command, "upangle %d", &value) == 1) {

    probeUpAngle = constrain(value, 0, 90);

    Serial.println("Probe up angle updated.");

    return;
  }

  // Change probe down angle
  if (sscanf(command, "downangle %d", &value) == 1) {

    probeDownAngle = constrain(value, 0, 90);

    Serial.println("Probe down angle updated.");

    return;
  }

  // Set angle limits: limit 1 60 120
  if (
    sscanf(command, "limit %d %d %d",
           &servoNumber, &angle, &value) == 3
  ) {

    if (servoNumber >= 1 && servoNumber <= 6) {

      uint8_t index = servoNumber - 1;

      if (servoEnabled[index] &&
          (min(currentAngle[index], targetAngle[index]) < angle ||
           max(currentAngle[index], targetAngle[index]) > value)) {
        Serial.println("Servo is outside those limits. Move it first.");
        return;
      }

      if (
        angle >= 0 &&
        value <= 180 &&
        angle < value
      ) {

        minAngle[index] = angle;
        maxAngle[index] = value;

        Serial.println("Servo limits updated.");

      } else {
        Serial.println("Invalid limits.");
      }

    } else {
      Serial.println("Servo number must be 1 to 6.");
    }

    return;
  }

  // Display status
  if (strcmp(command, "status") == 0) {
    showStatus();
    return;
  }

  // Help
  if (strcmp(command, "help") == 0) {

    Serial.println("\n========== COMMANDS ==========");

    Serial.println("on 1 90     - Enable arm servo 1 at 90 degrees");
    Serial.println("on 2 90     - Enable arm servo 2 at 90 degrees");
    Serial.println("on p 90     - Enable both probe servos");
    Serial.println("off 1       - Disable arm servo 1");
    Serial.println("off p       - Disable both probes");

    Serial.println("s 1 100     - Move arm servo 1 to 100 degrees");
    Serial.println("p 45        - Move both probes to 45 degrees");

    Serial.println("up          - Move probes to up angle");
    Serial.println("down        - Move probes to down angle");

    Serial.println("speed 20    - Set movement delay");
    Serial.println("limit 1 60 120 - Set servo 1 limits");

    Serial.println("upangle 90  - Set probe up position");
    Serial.println("downangle 0 - Set probe down position");

    Serial.println("status      - Display servo status");
    Serial.println("stop or !   - Emergency stop");
    Serial.println("reset       - Clear emergency stop");
    Serial.println("help        - Show commands");

    Serial.println("==============================");

    return;
  }

  Serial.println("Unknown command. Type help.");
}


// =====================================================
// READ SERIAL INPUT
// =====================================================

void readSerial() {

  while (Serial.available()) {

    char c = Serial.read();

    if (c == '!') {
      emergencyStop();
      inputIndex = 0;
      return;
    }

    if (c == '\n' || c == '\r') {

      if (inputIndex > 0) {

        while (inputIndex > 0 && inputBuffer[inputIndex - 1] == ' ') inputIndex--;
        inputBuffer[inputIndex] = '\0';
        for (uint8_t i = 0; i < inputIndex; i++) inputBuffer[i] = tolower(inputBuffer[i]);

        processCommand(inputBuffer);

        inputIndex = 0;
      }
    }

    else if (inputIndex < sizeof(inputBuffer) - 1) {

      inputBuffer[inputIndex++] = c;
    }
  }
}


// =====================================================
// SETUP
// =====================================================

void setup() {

  Serial.begin(115200);

  delay(500);

  Serial.println("\n================================");
  Serial.println(" NETTRACE SIX SERVO CONTROLLER");
  Serial.println("================================");

  Serial.println("MG995 arm servos: GPIO 18, 19, 20, 21");
  Serial.println("MG90S probe servos: GPIO 22, 23");

  Serial.println("All servos start OFF.");
  Serial.println("Type help for commands.");

  Serial.println("================================");
}


// =====================================================
// MAIN LOOP
// =====================================================

void loop() {

  readSerial();

  updateServos();
}
