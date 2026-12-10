#pragma once
// One flower's hardware: servo, NeoPixel and HC-SR04, with eased movement.
// Commands and telemetry are the same text lines as GardenFlowers.ino:
//   "A" / "M"  auto / manual        "S5"   sensitivity 1-10
//   "V50"      speed 25-200 %       "C120" cap servo travel (1-180)
//   "R0"/"R1"  LED direction        a number -> manual, move to that angle
//   telemetry: "DIST 42 ANGLE 90 MODE M SENS 2 SPEED 30 CAP 120 REV 0"

// Wiring, the same on both flowers (GPIO 25 and 27 are damaged on flower 2):
const byte SERVO_PIN = 13;
const byte LED_PIN = 26;   // NeoPixel DIN, via 270 ohm
const byte TRIG_PIN = 32;  // HC-SR04 Trig
const byte ECHO_PIN = 33;  // HC-SR04 Echo, through a 1k / 2k voltage divider

const int SERVO_MIN_US = 544;  // pulse widths for 0 and 180 degrees
const int SERVO_MAX_US = 2400;
const int DEFAULT_SERVO_LIMIT = 120;
// Standalone auto mode: 0 degrees at NEAR_CM, the cap at NEAR_CM + rangeCm.
const int NEAR_CM = 5;
// One move takes (MIN_MOVE_MS + MS_PER_DEG * degrees) at 100 % speed.
const float MIN_MOVE_MS = 250;
const float MS_PER_DEG = 5;
const unsigned long STEP_MS = 15;  // servo update interval

class Flower {
  Servo servo;
  Adafruit_NeoPixel led{1, LED_PIN, NEO_RGB + NEO_KHZ800};

  bool reversedOpening = false;
  int sensitivity = 2;
  int rangeCm = 50;  // = 100 / sensitivity
  int servoSpeed = 30;
  int servoLimit = DEFAULT_SERVO_LIMIT;

  // The current move is a cubic Bezier curve from p0 to p3 over moveMs.
  float position = 0, target = 0;
  float p0 = 0, p1 = 0, p2 = 0, p3 = 0;
  unsigned long moveStart = 0, lastStep = 0;
  float moveMs = 1;
  int lastBrightness = -1;

  long lastCm = -1;
  long history[5] = {-1, -1, -1, -1, -1};
  int historyIndex = 0;

  float bezier(float t) const {
    float u = 1 - t;
    return u * u * u * p0 + 3 * u * u * t * p1 + 3 * u * t * t * p2 + t * t * t * p3;
  }

  float bezierSlope(float t) const {
    float u = 1 - t;
    return 3 * u * u * (p1 - p0) + 6 * u * t * (p2 - p1) + 3 * t * t * (p3 - p2);
  }

  float moveProgress(unsigned long now) const {
    float t = (now - moveStart) / moveMs;
    return t > 1 ? 1 : t;
  }

  void moveTo(float newTarget) {
    newTarget = constrain(newTarget, 0.0f, (float)servoLimit);
    unsigned long now = lastStep;
    float velocity = bezierSlope(moveProgress(now)) / moveMs;
    float start = position;
    float distance = fabsf(newTarget - start);
    float ms = (MIN_MOVE_MS + MS_PER_DEG * distance) * 100.0f / servoSpeed;
    // Already moving that way: shorten the move to keep the current speed.
    if (velocity * (newTarget - start) > 0) {
      ms = constrain(3 * distance / fabsf(velocity), 100.0f, ms);
    }
    target = newTarget;
    moveMs = ms;
    moveStart = now;
    p0 = start;
    p1 = start + velocity * ms / 3;  // = start at rest -> slow start
    p2 = newTarget;                  // -> slow stop
    p3 = newTarget;
  }

  void writeServo(float deg) {
    servo.writeMicroseconds(SERVO_MIN_US + deg * (SERVO_MAX_US - SERVO_MIN_US) / 180.0f);
  }

  // Returns cm, or -1 when no echo comes back within ~2.5 m.
  long readDistanceCm() {
    digitalWrite(TRIG_PIN, LOW);
    delayMicroseconds(2);
    digitalWrite(TRIG_PIN, HIGH);
    delayMicroseconds(10);
    digitalWrite(TRIG_PIN, LOW);
    long us = pulseIn(ECHO_PIN, HIGH, 15000);
    if (us == 0) return -1;
    return us / 29 / 2;
  }

  long medianDistance() const {
    long v[5];
    int n = 0;
    for (int i = 0; i < 5; i++) {
      if (history[i] > 0) v[n++] = history[i];
    }
    if (n == 0) return -1;
    for (int i = 1; i < n; i++) {
      long x = v[i];
      int j = i - 1;
      while (j >= 0 && v[j] > x) { v[j + 1] = v[j]; j--; }
      v[j + 1] = x;
    }
    return v[n / 2];
  }

public:
  bool autoMode = true;  // follows its own sensor until a server says otherwise

  void begin() {
    pinMode(TRIG_PIN, OUTPUT);
    digitalWrite(TRIG_PIN, LOW);
    pinMode(ECHO_PIN, INPUT);
    ESP32PWM::allocateTimer(0);
    servo.setPeriodHertz(50);
    servo.attach(SERVO_PIN, SERVO_MIN_US, SERVO_MAX_US);
    writeServo(position);
    led.begin();
    led.clear();
    led.show();
  }

  void handleCommand(String line) {
    line.trim();
    if (line.length() == 0) return;
    if (line == "R0" || line == "R1") {
      reversedOpening = line == "R1";
    } else if (line.startsWith("C")) {
      long limit = line.substring(1).toInt();
      if (limit < 1 || limit > 180 || limit == servoLimit) return;
      servoLimit = limit;
      if (position > servoLimit) {
        position = servoLimit;
        writeServo(position);
      }
      if (target > servoLimit) moveTo(servoLimit);
    } else if (line.startsWith("V")) {
      servoSpeed = constrain((int)line.substring(1).toInt(), 25, 200);
      if (moveProgress(lastStep) < 1) moveTo(target);
    } else if (line.startsWith("S")) {
      sensitivity = constrain((int)line.substring(1).toInt(), 1, 10);
      rangeCm = 100 / sensitivity;
    } else if (line == "A") {
      autoMode = true;
    } else if (line == "M") {
      autoMode = false;
      moveTo(position);  // ease to a stop
    } else {
      autoMode = false;
      float angle = constrain((int)line.toInt(), 0, servoLimit);
      if (angle != target) moveTo(angle);
    }
  }

  void measure() {
    lastCm = readDistanceCm();
    history[historyIndex] = lastCm;
    historyIndex = (historyIndex + 1) % 5;
    long cm = medianDistance();
    if (autoMode && cm > 0) {
      float c = constrain(cm, (long)NEAR_CM, (long)(NEAR_CM + rangeCm));
      float newTarget = (c - NEAR_CM) * servoLimit / rangeCm;
      if (fabsf(newTarget - target) >= 1.5f) moveTo(newTarget);
    }
  }

  // Moves the servo along its curve and keeps the LED in step with it.
  void step(unsigned long now) {
    if (now - lastStep >= STEP_MS) {
      lastStep = now;
      position = constrain(bezier(moveProgress(now)), 0.0f, (float)servoLimit);
      writeServo(position);
    }
    byte level = byte(255.0f * position / servoLimit + 0.5f);
    if (reversedOpening) level = 255 - level;
    if (level != lastBrightness) {
      led.setPixelColor(0, level, (level * 135UL + 127) / 255, 0);  // orange
      led.show();
      lastBrightness = level;
    }
  }

  String telemetry() const {
    char line[96];
    snprintf(line, sizeof line, "DIST %ld ANGLE %d MODE %c SENS %d SPEED %d CAP %d REV %d",
             lastCm, (int)(position + 0.5f), autoMode ? 'A' : 'M', sensitivity, servoSpeed,
             servoLimit, reversedOpening ? 1 : 0);
    return String(line);
  }
};
