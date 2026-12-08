#include <Adafruit_NeoPixel.h>
#include <Servo.h>

// Servo pulse widths for 0 and 180 degrees (the Servo library's defaults)
const int SERVO_MIN_US = 544;
const int SERVO_MAX_US = 2400;
const int DEFAULT_SERVO_LIMIT = 120;

// Auto mode: the servo turns 0-180 degrees as the distance goes from
// NEAR_CM to NEAR_CM + rangeCm. Higher sensitivity = shorter range =
// small hand movements turn the servo a lot.
const int NEAR_CM = 5;     // this close or closer -> 0 degrees
// Move timing: how long one move takes = MIN_MOVE_MS + MS_PER_DEG * degrees
// e.g. 10 degrees -> 300 ms, 90 degrees -> 700 ms, 180 degrees -> 1150 ms
const float MIN_MOVE_MS = 250;
const float MS_PER_DEG = 5;
const unsigned long STEP_MS = 15;  // how often the servo position is updated
const byte FLOWER1_LED_PIN = 3;
const byte FLOWER2_LED_PIN = 3;
Adafruit_NeoPixel led(1, FLOWER1_LED_PIN, NEO_RGB + NEO_KHZ800);

class Flower {
  bool reversedOpening = false;
  const byte trigPin;
  const byte echoPin;
  const byte servoPin;
  int sensitivity = 2;       // 1 (least) to 10 (most), set from the web page
  int rangeCm = 50;          // = 100 / sensitivity

  int servoSpeed = 30;  // percent of the baseline movement speed
  int servoLimit = DEFAULT_SERVO_LIMIT;

  Servo servo;
  bool autoMode = true;      // start following the distance sensor
  float position = 90;       // where the servo is now (fractional degrees)
  float target = 90;         // where it is heading
  long lastCm = -1;

  // The current move is a cubic Bezier curve from p0 to p3 over moveMs.
  //   p0 = start, p3 = end.
  //   p2 = p3 makes the move slow down to a stop at the end (ease-out).
  //   p1 = p0 makes it start slowly from rest (ease-in); when the servo is
  //   already moving, p1 is set so the new curve continues at the same speed.
  float p0 = 90, p1 = 90, p2 = 90, p3 = 90;
  unsigned long moveStart = 0;
  float moveMs = 1;

  // Last 5 distance readings; the median throws away the occasional wild reading
  long history[5] = {-1, -1, -1, -1, -1};
  int historyIndex = 0;

  unsigned long lastStep = 0;

  // Position on the curve at progress t (0..1)
  float bezier(float t) {
    float u = 1 - t;
    return u * u * u * p0 + 3 * u * u * t * p1 + 3 * u * t * t * p2 + t * t * t * p3;
  }

  // Slope of the curve at t, in degrees per whole move
  float bezierSlope(float t) {
    float u = 1 - t;
    return 3 * u * u * (p1 - p0) + 6 * u * t * (p2 - p1) + 3 * t * t * (p3 - p2);
  }

  float moveProgress(unsigned long now) {
    float t = (now - moveStart) / moveMs;
    return t > 1 ? 1 : t;
  }

  // Start a new eased move from wherever the servo is now to newTarget
  void moveTo(float newTarget) {
    newTarget = constrain(newTarget, 0, servoLimit);
    // Start the new curve from the moment `position` was last calculated, so
    // there is no pause before the servo continues.
    unsigned long now = lastStep;
    float velocity = bezierSlope(moveProgress(now)) / moveMs;  // degrees per ms (0 when at rest)
    float start = position;
    float distance = abs(newTarget - start);

    float ms = (MIN_MOVE_MS + MS_PER_DEG * distance) * 100.0 / servoSpeed;
    // Already moving toward the target? Shorten the move so the curve can keep
    // the current speed without overshooting.
    if (velocity * (newTarget - start) > 0) {
      ms = constrain(3 * distance / abs(velocity), 100, ms);
    }

    target = newTarget;
    moveMs = ms;
    moveStart = now;
    p0 = start;
    p1 = start + velocity * ms / 3;  // = start when at rest -> slow start
    p2 = newTarget;                  // -> slow stop
    p3 = newTarget;
  }

  // HC-SR04: a 10 us pulse on Trig starts a measurement; Echo then stays HIGH
  // for as long as the sound took to go out and come back.
  // Returns distance in cm, or -1 if no echo came back.
  long readDistanceCm() {
    digitalWrite(trigPin, LOW);
    delayMicroseconds(2);
    digitalWrite(trigPin, HIGH);
    delayMicroseconds(10);
    digitalWrite(trigPin, LOW);
    long us = pulseIn(echoPin, HIGH, 15000);  // give up after 15 ms (~2.5 m)
    if (us == 0) return -1;
    return us / 29 / 2;  // sound travels ~29 us per cm; divide by 2 for the round trip
  }

  // Median of the valid readings in history, or -1 if there are none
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

  void writeServo(float deg) {
    servo.writeMicroseconds(SERVO_MIN_US + deg * (SERVO_MAX_US - SERVO_MIN_US) / 180.0);
  }

public:
  Flower(byte trig, byte echo, byte signal) : trigPin(trig), echoPin(echo), servoPin(signal) {}

  byte ledBrightness() const {
    byte level = byte(255.0f * position / servoLimit + 0.5f);
    return reversedOpening ? 255 - level : level;
  }

  void begin() {
    pinMode(trigPin, OUTPUT);
    pinMode(echoPin, INPUT);
    servo.attach(servoPin, SERVO_MIN_US, SERVO_MAX_US);
    writeServo(position);
  }

  // Commands from the computer, one per line:
  //   "A"      -> auto mode (follow the distance sensor)
  //   "M"      -> manual mode (stop where it is)
  //   "S5"     -> set sensitivity (1-10)
  //   "V50"    -> set movement speed (25-200% of the default)
  //   "C120"   -> cap servo travel at 120 degrees
  //   a number -> manual mode and move to that angle, e.g. "120"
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
      servoSpeed = constrain(line.substring(1).toInt(), 25, 200);
      if (moveProgress(lastStep) < 1) moveTo(target);
    } else if (line.startsWith("S")) {
      sensitivity = constrain(line.substring(1).toInt(), 1, 10);
      rangeCm = 100 / sensitivity;
    } else if (line == "A") {
      autoMode = true;
    } else if (line == "M") {
      autoMode = false;
      moveTo(position);  // ease to a stop
    } else {
      autoMode = false;
      float angle = constrain(line.toInt(), 0, servoLimit);
      if (angle != target) moveTo(angle);
    }
  }

  void measure() {
    lastCm = readDistanceCm();
    history[historyIndex] = lastCm;
    historyIndex = (historyIndex + 1) % 5;

    long cm = medianDistance();
    if (autoMode && cm > 0) {
      float c = constrain(cm, NEAR_CM, NEAR_CM + rangeCm);
      float newTarget = (c - NEAR_CM) * servoLimit / rangeCm;
      if (abs(newTarget - target) >= 1.5) {  // ignore sensor noise
        moveTo(newTarget);
      }
    }
  }

  void step(unsigned long now) {
    if (now - lastStep >= STEP_MS) {
      lastStep = now;
      position = constrain(bezier(moveProgress(now)), 0, servoLimit);
      writeServo(position);
    }
  }

  void report(const char* prefix) {
    Serial.print(prefix);
    Serial.print("DIST ");
    Serial.print(lastCm);
    Serial.print(" ANGLE ");
    Serial.print((int)(position + 0.5));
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
};

Flower flower1(7, 8, 9);  // Trig, Echo, servo signal
Flower flower2(4, 5, 6);
unsigned long lastMeasure = 0, lastReport = 0;
bool measureSecond = false;
bool serverSchedulesPings = false;
Flower* ledFlower = &flower1;

void setup() {
  led.begin();

  Serial.begin(115200);
  Serial.setTimeout(20);
  flower1.begin();
  flower2.begin();
}

void loop() {
  static int lastBrightness = -1;
  if (Serial.available()) {
    String line = Serial.readStringUntil('\n');
    bool second = line.startsWith("2:");
    Flower& flower = second ? flower2 : flower1;
    if (second) line.remove(0, 2);
    line.trim();
    // The server marks its startup speed command to assign this board's LED.
    if (line.startsWith("V") && line.endsWith(" LED")) {
      if (ledFlower != &flower) {
        led.setPin(second ? FLOWER2_LED_PIN : FLOWER1_LED_PIN);
        ledFlower = &flower;
        lastBrightness = -1;
      }
      serverSchedulesPings = line.endsWith(" POLL LED");
      line.remove(line.length() - 4);
    }
    if (line == "PING") {
      if (serverSchedulesPings) {
        flower.measure();
        flower.report(second ? "2:" : "");
        Serial.println("PING DONE");
      }
    } else {
      flower.handleCommand(line);
    }
  }

  unsigned long now = millis();
  // Trigger one sensor at a time, leaving 60 ms between pings.
  if (!serverSchedulesPings && now - lastMeasure >= 60) {
    lastMeasure = now;
    (measureSecond ? flower2 : flower1).measure();
    measureSecond = !measureSecond;
    now = millis();
  }

  flower1.step(now);
  flower2.step(now);
  byte level = ledFlower->ledBrightness();
  if (level != lastBrightness) {
    led.setPixelColor(0, level, (level * 135UL + 127) / 255, 0);
    led.show();
    lastBrightness = level;
  }
  if (now - lastReport >= 100) {
    lastReport = now;
    if (serverSchedulesPings) {
      Serial.println("PING READY");
    } else {
      flower1.report("");
      flower2.report("2:");
    }
  }
}
