// GardenFlowers for ESP32 + RCWL-0516 (the Weather Twin wiring).
//
// One ESP32 per flower, each plugged into the computer by USB. Upload this SAME
// sketch to both boards: nothing needs changing per board. Then start the
// dashboard with both ports, flower 1 first:
//   npm start -- /dev/cu.usbserial-AAAA /dev/cu.usbserial-BBBB
//
// Speaks the same serial protocol as GardenFlowers.ino, so server.js and the
// dashboard work unchanged.
//
// Wiring (as on the Weather Twin flowers):
//   Servo signal    GPIO 13
//   NeoPixel DIN    GPIO 26 (via 270 ohm)
//   RCWL-0516 OUT   GPIO 27 on flower 1, GPIO 14 on flower 2
// Both sensor pins are read with a pull-down, so the unused one reads LOW and
// either board works as either flower.
//
// The RCWL-0516 only says "movement / no movement", not a distance. The board
// reports PRESENT_CM while the sensor's output is HIGH and -1
// ("no echo") otherwise. With the dashboard's default proximity limits
// (open 30 cm, closed 180 cm) that means: someone there -> the OTHER flower opens
// fully; nobody -> it closes.
//
// Libraries: ESP32Servo (Kevin Harrington), Adafruit NeoPixel.
// Board: "ESP32 Dev Module" from the "esp32 by Espressif Systems" package.
#include <Adafruit_NeoPixel.h>
#include <ESP32Servo.h>

const byte SERVO_PIN = 13;
const byte LED_PIN = 26;
const byte SENSOR_PINS[] = {27, 14};

// Servo pulse widths for 0 and 180 degrees (the Arduino Servo library's defaults)
const int SERVO_MIN_US = 544;
const int SERVO_MAX_US = 2400;
// Default servo travel cap; the dashboard's "Maximum opening (°)" sets it (1-180).
const int DEFAULT_SERVO_LIMIT = 120;

const long PRESENT_CM = 20;                 // reported while someone is there
// The RCWL is radar: it also "sees" its own flower moving next to it. Ignore it
// while this flower is open or moving, and for a while after a move ends.
const unsigned long IGNORE_AFTER_MOVE_MS = 2500;

// Move timing: how long one move takes = MIN_MOVE_MS + MS_PER_DEG * degrees
const float MIN_MOVE_MS = 250;
const float MS_PER_DEG = 5;
const unsigned long STEP_MS = 15;  // how often the servo position is updated

Servo servo;
Adafruit_NeoPixel led(1, LED_PIN, NEO_RGB + NEO_KHZ800);

// ---------- settings sent by the server ----------
bool reversedOpening = false;
int sensitivity = 2;      // only echoed back; the RCWL has no distance to scale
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

// ---------- presence sensor ----------
bool sensorHigh = false;
bool present = false;
unsigned long ignoreUntil = 0;

bool flowerOpen() {
  float closedAngle = reversedOpening ? servoLimit : 0;
  return fabsf(position - closedAngle) > 2;
}

void readSensor(unsigned long now) {
  sensorHigh = false;
  for (byte pin : SENSOR_PINS) {
    if (digitalRead(pin) == HIGH) sensorHigh = true;
  }
  bool moving = moveProgress(now) < 1;
  if (moving || flowerOpen()) ignoreUntil = now + IGNORE_AFTER_MOVE_MS;
  present = sensorHigh && (long)(now - ignoreUntil) >= 0;
}

long reportedCm(unsigned long now) {
  return present ? PRESENT_CM : -1;
}

// ---------- commands from the server (same as GardenFlowers.ino) ----------
//   "A" / "M"  auto / manual        "S5"   sensitivity (echoed only)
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

void report(const char* prefix, unsigned long now) {
  Serial.print(prefix);
  Serial.print("DIST ");
  Serial.print(reportedCm(now));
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
unsigned long lastReport = 0;

void setup() {
  Serial.begin(115200);
  Serial.setTimeout(20);

  for (byte pin : SENSOR_PINS) pinMode(pin, INPUT_PULLDOWN);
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
  unsigned long now = millis();

  if (Serial.available()) {
    String line = Serial.readStringUntil('\n');
    bool second = line.startsWith("2:");
    if (second) line.remove(0, 2);
    line.trim();
    // The server's first command tells this board which flower it is.
    if (line.startsWith("V") && line.endsWith(" LED")) {
      isFlower2 = second;
      serverSchedulesPings = line.endsWith(" POLL LED");
      line.remove(line.length() - 4);
      if (serverSchedulesPings) line.remove(line.length() - 5);  // " POLL"
    }
    if (line == "PING") {
      if (serverSchedulesPings) {
        readSensor(millis());
        report(second ? "2:" : "", millis());
        Serial.println("PING DONE");
      }
    } else {
      handleCommand(line);
    }
    now = millis();
  }

  readSensor(now);

  // Without a server, auto mode simply rests closed: this flower's sensor is
  // meant to open the OTHER flower, which only the server can do.
  if (autoMode && target != 0 && !reversedOpening) moveTo(0);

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
      report(isFlower2 ? "2:" : "", now);
    }
  }
}
