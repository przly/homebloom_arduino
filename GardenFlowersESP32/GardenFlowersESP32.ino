// GardenFlowers for ESP32 + HC-SR04 distance sensor.
//
// One ESP32 per flower, each plugged into the computer by USB. Upload this SAME
// sketch to both boards: nothing needs changing per board. Then start the
// dashboard with both ports, flower 1 first:
//   npm start -- /dev/cu.usbserial-0001 /dev/cu.usbserial-210
//
// Speaks the same serial protocol as GardenFlowers.ino, so server.js and the
// dashboard work unchanged.
//
// Wiring (same on both flowers; GPIO 25 and 27 are avoided because they are
// damaged on flower 2):
//   Servo signal       GPIO 13
//   NeoPixel DIN       GPIO 26 (via 270 ohm)
//   HC-SR04 Trig       GPIO 32
//   HC-SR04 Echo       GPIO 33  <- through a voltage divider: the HC-SR04 sends
//                                  5 V and ESP32 pins only take 3.3 V
//                                  (Echo -> 1 kOhm -> GPIO 33 -> 2 kOhm -> GND)
//   HC-SR04 VCC / GND  ESP32 VIN (5 V) / GND
//
// The RCWL-0516 version is kept in GardenFlowersESP32_RCWL.
//
// Libraries: ESP32Servo (Kevin Harrington), Adafruit NeoPixel.
// Board: "ESP32 Dev Module" from the "esp32 by Espressif Systems" package.
#include <Adafruit_NeoPixel.h>
#include <ESP32Servo.h>

const byte SERVO_PIN = 13;
const byte LED_PIN = 26;
const byte TRIG_PIN = 32;
const byte ECHO_PIN = 33;

// Servo pulse widths for 0 and 180 degrees (the Arduino Servo library's defaults)
const int SERVO_MIN_US = 544;
const int SERVO_MAX_US = 2400;
// Default servo travel cap; the dashboard's "Maximum opening (°)" sets it (1-180).
const int DEFAULT_SERVO_LIMIT = 120;

// Auto mode (only used without the server): the servo turns from 0 to the cap
// as the distance goes from NEAR_CM to NEAR_CM + rangeCm.
const int NEAR_CM = 5;
// Move timing: how long one move takes = MIN_MOVE_MS + MS_PER_DEG * degrees
const float MIN_MOVE_MS = 250;
const float MS_PER_DEG = 5;
const unsigned long STEP_MS = 15;  // how often the servo position is updated

Servo servo;
Adafruit_NeoPixel led(1, LED_PIN, NEO_RGB + NEO_KHZ800);

// ---------- settings sent by the server ----------
bool reversedOpening = false;
int sensitivity = 2;      // 1 (least) to 10 (most)
int rangeCm = 50;         // = 100 / sensitivity
int servoSpeed = 30;      // percent of the baseline movement speed
int servoLimit = DEFAULT_SERVO_LIMIT;
bool autoMode = true;     // the server switches this to manual straight away

// ---------- eased movement (same as GardenFlowers.ino) ----------
float position = 0;       // start closed
float target = 0;
float p0 = 0, p1 = 0, p2 = 0, p3 = 0;
unsigned long moveStart = 0;
float moveMs = 1;
unsigned long lastStep = 0;

float bezier(float t) {
  float u = 1 - t;
  return u * u * u * p0 + 3 * u * u * t * p1 + 3 * u * t * t * p2 + t * t * t * p3;
}

float bezierSlope(float t) {
  float u = 1 - t;
  return 3 * u * u * (p1 - p0) + 6 * u * t * (p2 - p1) + 3 * t * t * (p3 - p2);
}

float moveProgress(unsigned long now) {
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
  if (velocity * (newTarget - start) > 0) {
    ms = constrain(3 * distance / fabsf(velocity), 100.0f, ms);
  }

  target = newTarget;
  moveMs = ms;
  moveStart = now;
  p0 = start;
  p1 = start + velocity * ms / 3;
  p2 = newTarget;
  p3 = newTarget;
}

void writeServo(float deg) {
  servo.writeMicroseconds(SERVO_MIN_US + deg * (SERVO_MAX_US - SERVO_MIN_US) / 180.0f);
}

// ---------- HC-SR04 ----------
long lastCm = -1;
long history[5] = {-1, -1, -1, -1, -1};  // median of the last 5 drops wild readings
int historyIndex = 0;

// A 10 us pulse on Trig starts a measurement; Echo then stays HIGH for as long
// as the sound took to go out and come back. Returns cm, or -1 if no echo.
long readDistanceCm() {
  digitalWrite(TRIG_PIN, LOW);
  delayMicroseconds(2);
  digitalWrite(TRIG_PIN, HIGH);
  delayMicroseconds(10);
  digitalWrite(TRIG_PIN, LOW);
  long us = pulseIn(ECHO_PIN, HIGH, 15000);  // give up after 15 ms (~2.5 m)
  if (us == 0) return -1;
  return us / 29 / 2;  // ~29 us per cm; divide by 2 for the round trip
}

long medianDistance() {
  long v[5];
  int n = 0;
  for (int i = 0; i < 5; i++) {
    if (history[i] > 0) v[n++] = history[i];
  }
  if (n == 0) return -1;
  for (int i = 1; i < n; i++) {  // insertion sort, n <= 5
    long x = v[i];
    int j = i - 1;
    while (j >= 0 && v[j] > x) { v[j + 1] = v[j]; j--; }
    v[j + 1] = x;
  }
  return v[n / 2];
}

void measure() {
  lastCm = readDistanceCm();
  history[historyIndex] = lastCm;
  historyIndex = (historyIndex + 1) % 5;

  long cm = medianDistance();
  if (autoMode && cm > 0) {
    float c = constrain(cm, (long)NEAR_CM, (long)(NEAR_CM + rangeCm));
    float newTarget = (c - NEAR_CM) * servoLimit / rangeCm;
    if (fabsf(newTarget - target) >= 1.5f) moveTo(newTarget);  // ignore sensor noise
  }
}

// ---------- commands from the server (same as GardenFlowers.ino) ----------
//   "A" / "M"  auto / manual        "S5"   sensitivity 1-10
//   "V50"      speed 25-200 %       "C120" cap servo travel (1-180)
//   "R0"/"R1"  LED direction        a number -> manual, move to that angle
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

void report(const char* prefix) {
  Serial.print(prefix);
  Serial.print("DIST ");
  Serial.print(lastCm);
  Serial.print(" ANGLE ");
  Serial.print((int)(position + 0.5f));
  Serial.print(" MODE ");
  Serial.print(autoMode ? "A" : "M");
  Serial.print(" SENS ");
  Serial.print(sensitivity);
  Serial.print(" SPEED ");
  Serial.print(servoSpeed);
  Serial.print(" CAP ");
  Serial.print(servoLimit);
  Serial.print(" REV ");
  Serial.println(reversedOpening ? 1 : 0);
}

byte ledBrightness() {
  byte level = byte(255.0f * position / servoLimit + 0.5f);
  return reversedOpening ? 255 - level : level;
}

// The server addresses flower 2 with a "2:" prefix. This board is a single
// flower, so it answers to either prefix and replies with the one it was given.
bool isFlower2 = false;
bool serverSchedulesPings = false;
unsigned long lastMeasure = 0, lastReport = 0;

void setup() {
  Serial.begin(115200);
  Serial.setTimeout(20);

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

void loop() {
  static int lastBrightness = -1;

  if (Serial.available()) {
    String line = Serial.readStringUntil('\n');
    bool second = line.startsWith("2:");
    if (second) line.remove(0, 2);
    line.trim();
    // The server's first command tells this board which flower it is.
    if (line.startsWith("V") && line.endsWith(" LED")) {
      isFlower2 = second;
      serverSchedulesPings = line.endsWith(" POLL LED");
      line.remove(line.length() - 4);                            // " LED"
      if (serverSchedulesPings) line.remove(line.length() - 5);  // " POLL"
    }
    if (line == "PING") {
      // Two boards: the server takes turns pinging them, so the two sensors
      // never hear each other's sound.
      if (serverSchedulesPings) {
        measure();
        report(second ? "2:" : "");
        Serial.println("PING DONE");
      }
    } else {
      handleCommand(line);
    }
  }

  unsigned long now = millis();
  // One board (or no server): measure every 60 ms on our own.
  if (!serverSchedulesPings && now - lastMeasure >= 60) {
    lastMeasure = now;
    measure();
    now = millis();
  }

  if (now - lastStep >= STEP_MS) {
    lastStep = now;
    position = constrain(bezier(moveProgress(now)), 0.0f, (float)servoLimit);
    writeServo(position);
  }

  int level = ledBrightness();
  if (level != lastBrightness) {
    led.setPixelColor(0, level, (level * 135UL + 127) / 255, 0);  // orange
    led.show();
    lastBrightness = level;
  }

  if (now - lastReport >= 100) {
    lastReport = now;
    if (serverSchedulesPings) {
      Serial.println("PING READY");
    } else {
      report(isFlower2 ? "2:" : "");
    }
  }
}
