#pragma once
// Flower 1: makes the Wi-Fi, serves the dashboard and does everything
// server.js does on the Mac. Flower 2 connects to it over Wi-Fi.
//
// The web server (ESP-IDF's esp_http_server) runs in its own task, so the
// servos keep moving while a page loads. gardenLock keeps that task and loop()
// from changing the flowers at the same time.

#include <LittleFS.h>
#include <ESPmDNS.h>
#include <esp_http_server.h>
#include <mbedtls/sha256.h>
#include <functional>
#include "dashboard_assets.h"

// ---------- the same settings as server.js ----------
const uint32_t DISTANCE_HISTORY_MS = 30000;
const uint32_t AUTO_SAMPLE_WINDOW_MS = 750;
const uint32_t AUTO_ECHO_TIMEOUT_MS = 750;
const long AUTO_RECOVERY_SPREAD_CM = 5;
const uint32_t AUTO_UPDATE_INTERVAL_MS = 180;
const int AUTO_ANGLE_DEADBAND = 3;
const int DEFAULT_SERVO_SPEED = 30;
const uint32_t DEMO_STEP_MS = 4000;
const uint32_t DEFAULT_DEMO_IDLE_MS = 10000;
const long MAX_DEMO_IDLE_SECONDS = 3600;
const int APPROACH_READINGS = 3;
const uint32_t PROFILE_ONLINE_MS = 15000;
const uint32_t PROFILE_EXPIRY_MS = 10UL * 60 * 1000;
const size_t PROFILE_BODY_LIMIT = 3 * 1024 * 1024;

const uint32_t SENSOR_GAP_MS = 60;     // quiet time between the two sensors' pings
const uint32_t PING_RETRY_MS = 1000;   // ask flower 2 again if a reply is lost
const uint32_t LINK_TIMEOUT_MS = 3000; // flower 2 silent this long = gone
const int HISTORY_SIZE = 330;          // 30 s of chart history at 10 readings/s
const uint32_t HISTORY_STEP_MS = 100;

SemaphoreHandle_t gardenLock;
struct Locked {
  Locked() { xSemaphoreTake(gardenLock, portMAX_DELAY); }
  ~Locked() { xSemaphoreGive(gardenLock); }
};

// ---------- JSON helpers ----------
void appendJsonString(String& out, const String& s) {
  out += '"';
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if ((uint8_t)c < 0x20) {
          char escaped[8];
          snprintf(escaped, sizeof escaped, "\\u%04x", c);
          out += escaped;
        } else {
          out += c;
        }
    }
  }
  out += '"';
}

// A whole number like JavaScript's /^[+-]?\d+$/.
bool parseWhole(String text, long& value) {
  text.trim();
  if (text.length() == 0 || text.length() > 9) return false;
  size_t i = (text[0] == '+' || text[0] == '-') ? 1 : 0;
  if (i == text.length()) return false;
  for (size_t j = i; j < text.length(); j++) {
    if (!isDigit(text[j])) return false;
  }
  value = text.toInt();
  return true;
}

struct Reply {
  int status;
  String text;
};

// ---------- one flower, as server.js's createFlowerController ----------
class FlowerController {
public:
  std::function<bool(const String&)> send;  // false when the flower is not connected
  std::function<bool()> isConnected;

  bool hasTelemetry = false;
  long cm = 0;
  int angle = 90;
  bool stateAuto = true;
  int sens = 2;
  int speed = -1;
  int servoLimit = DEFAULT_SERVO_LIMIT;
  bool calibratedAuto = true;
  bool reversedOpening = false;
  bool hasLimits = false;
  int limitOpen = 30, limitClosed = 180;

private:
  struct Sample { uint32_t t; long cm; int angle; };
  Sample history[HISTORY_SIZE];
  int historyStart = 0, historyCount = 0;
  struct Reading { uint32_t t; long cm; };
  Reading recent[5];
  int recentCount = 0;
  int reportedLimit = -1;
  uint32_t lastLimitSync = 0, lastDirectionSync = 0, lastNativeStop = 0;
  int lastAutoAngle = -1;
  bool autoUpdated = false;
  uint32_t lastAutoUpdate = 0;
  bool hasProximity = false;
  long proximityCm = -1;
  bool missingEcho = false;
  uint32_t missingEchoSince = 0;
  bool waitingForStableDistance = true;

  void resetAuto() {
    lastAutoAngle = -1;
    autoUpdated = false;
  }

public:
  // Drives this flower from the other flower's sensor (Proximity mode).
  void autoUpdate(uint32_t now) {
    if (!calibratedAuto || !hasProximity || !hasTelemetry || !isConnected()) return;
    if (autoUpdated && now - lastAutoUpdate < AUTO_UPDATE_INTERVAL_MS) return;
    float opening = 0;
    if (proximityCm < 0) {
      if (now - missingEchoSince < AUTO_ECHO_TIMEOUT_MS) return;
    } else {
      long samples[5];
      int n = 0;
      for (int i = 0; i < recentCount; i++) {
        if (now - recent[i].t <= AUTO_SAMPLE_WINDOW_MS) samples[n++] = recent[i].cm;
      }
      if (n < 3) return;
      if (waitingForStableDistance) {
        long lo = samples[n - 3], hi = lo;
        for (int i = n - 3; i < n; i++) {
          lo = min(lo, samples[i]);
          hi = max(hi, samples[i]);
        }
        if (hi - lo > AUTO_RECOVERY_SPREAD_CM) return;
        waitingForStableDistance = false;
      }
      for (int i = 1; i < n; i++) {
        long x = samples[i];
        int j = i - 1;
        while (j >= 0 && samples[j] > x) { samples[j + 1] = samples[j]; j--; }
        samples[j + 1] = x;
      }
      float c = (samples[n / 2] + samples[(n - 1) / 2]) / 2.0f;
      float t = constrain((c - limitClosed) / float(limitOpen - limitClosed), 0.0f, 1.0f);
      opening = t * t * t * (t * (6 * t - 15) + 10);  // quintic easing near the ends
    }
    int newAngle = (int)lroundf(servoLimit * (reversedOpening ? 1 - opening : opening));
    if (newAngle == lastAutoAngle || (lastAutoAngle >= 0 && newAngle > 0 && newAngle < servoLimit
        && abs(newAngle - lastAutoAngle) < AUTO_ANGLE_DEADBAND)) return;
    if (!send(String(newAngle))) return;
    lastAutoAngle = newAngle;
    lastAutoUpdate = now;
    autoUpdated = true;
  }

  // Reads a "DIST ..." line. Returns false if it is not telemetry.
  bool readTelemetry(const String& line, uint32_t now, long& cmOut) {
    long c;
    int a, s, sp = -1, cap = -1, rev = -1;
    char m;
    int n = sscanf(line.c_str(), "DIST %ld ANGLE %d MODE %c SENS %d SPEED %d CAP %d REV %d",
                   &c, &a, &m, &s, &sp, &cap, &rev);
    if (n < 4 || (m != 'A' && m != 'M')) return false;
    if (n >= 7 && (rev == 1) != reversedOpening && now - lastDirectionSync >= 300) {
      lastDirectionSync = now;
      send(reversedOpening ? "R1" : "R0");
    }
    reportedLimit = n >= 6 ? cap : -1;
    if (reportedLimit >= 0 && reportedLimit != servoLimit && now - lastLimitSync >= 300) {
      lastLimitSync = now;
      send("C" + String(servoLimit));
    }
    cm = c;
    angle = a;
    stateAuto = m == 'A';
    sens = s;
    speed = n >= 5 ? sp : -1;
    hasTelemetry = true;

    bool due = historyCount == 0
        || now - history[(historyStart + historyCount - 1) % HISTORY_SIZE].t >= HISTORY_STEP_MS;
    if (due) {
      if (historyCount == HISTORY_SIZE) {
        historyStart = (historyStart + 1) % HISTORY_SIZE;
        historyCount--;
      }
      history[(historyStart + historyCount) % HISTORY_SIZE] = {now, c, a};
      historyCount++;
    }
    // The firmware starts in its own auto mode after a reset; take over.
    if (stateAuto && calibratedAuto && now - lastNativeStop >= 300) {
      lastNativeStop = now;
      if (send("M")) resetAuto();
    }
    autoUpdate(now);
    cmOut = c;
    return true;
  }

  // A reading from the OTHER flower's sensor.
  void readProximity(long c, uint32_t now) {
    hasProximity = true;
    proximityCm = c;
    if (c >= 0) {
      missingEcho = false;
      if (recentCount == 5) {
        memmove(recent, recent + 1, sizeof(Reading) * 4);
        recentCount--;
      }
      recent[recentCount++] = {now, c};
    } else {
      if (!missingEcho) {
        missingEcho = true;
        missingEchoSince = now;
      }
      waitingForStableDistance = true;
      recentCount = 0;
    }
    autoUpdate(now);
  }

  void snapshotJson(String& out, uint32_t now) const {
    bool autoNow = calibratedAuto || stateAuto;
    out += "{\"cm\":";
    out += hasTelemetry ? String(cm) : String("null");
    out += ",\"angle\":" + String(angle);
    out += ",\"auto\":";
    out += autoNow ? "true" : "false";
    out += ",\"sens\":" + String(sens);
    out += ",\"speed\":";
    out += speed >= 0 ? String(speed) : String("null");
    out += ",\"mode\":";
    out += autoNow ? "\"auto\"" : "\"manual\"";
    out += ",\"limits\":{\"open\":" + String(limitOpen) + ",\"closed\":" + String(limitClosed) + "}";
    out += ",\"servoLimit\":" + String(servoLimit);
    out += ",\"servoClampSupported\":";
    out += reportedLimit >= 0 ? "true" : "false";
    out += ",\"distance\":[";
    bool first = true;
    for (int i = 0; i < historyCount; i++) {
      const Sample& sample = history[(historyStart + i) % HISTORY_SIZE];
      uint32_t age = now - sample.t;
      if (age > DISTANCE_HISTORY_MS) continue;
      if (!first) out += ',';
      first = false;
      out += '[' + String(age) + ',' + String(sample.cm) + ',' + String(sample.angle) + ']';
    }
    out += "],\"flowerAngles\":";
    out += reversedOpening
        ? "{\"closed\":" + String(servoLimit) + ",\"open\":0}"
        : "{\"closed\":0,\"open\":" + String(servoLimit) + "}";
    out += ",\"closeRemainingMs\":";
    if (calibratedAuto && missingEcho) {
      uint32_t waited = now - missingEchoSince;
      out += String(waited >= AUTO_ECHO_TIMEOUT_MS ? 0 : AUTO_ECHO_TIMEOUT_MS - waited);
    } else {
      out += "null";
    }
    out += '}';
  }

  // POST /servo-limit, /speed, /distance-limits, /mode, /angle, /sensitivity
  Reply control(const String& path, const std::function<bool(const char*, String&)>& param, uint32_t now) {
    String value;
    param("value", value);
    value.trim();
    bool newLimits = false;
    long open = 0, closed = 0, newServoLimit = -1, number;
    String command;
    if (path == "/servo-limit") {
      if (!parseWhole(value, number) || number < 1 || number > 180) {
        return {400, "Enter a whole angle from 1° to 180°."};
      }
      newServoLimit = number;
    } else if (path == "/speed") {
      if (!parseWhole(value, number) || number < 25 || number > 200) {
        return {400, "Servo speed must be between 25% and 200%."};
      }
      command = "V" + String(number);
    } else if (path == "/distance-limits") {
      String openText, closedText;
      param("open", openText);
      param("closed", closedText);
      if (!parseWhole(openText, open) || !parseWhole(closedText, closed) || open < 1 || closed < 1 || open == closed) {
        return {400, "Enter two different positive distances in whole centimeters."};
      }
      newLimits = true;
    } else if (path == "/mode" && (value == "auto" || value == "manual")) {
      command = value == "auto" ? "A" : "M";
    } else if (path == "/angle" || path == "/sensitivity") {
      if (!parseWhole(value, number)) return {400, "value must be a number"};
      command = path == "/sensitivity" ? "S" + String(constrain(number, 1L, 10L)) : String(max(0L, number));
    } else {
      return {404, "Not found"};
    }

    const char* notResponding = "Arduino not responding: the flower is not connected";
    if (path == "/speed" && speed < 0) return {409, "Upload the updated Arduino sketch to enable speed control."};
    if (newServoLimit >= 0) {
      bool ok = true;
      if (newServoLimit != servoLimit && reportedLimit >= 0) ok = send("C" + String(newServoLimit));
      else if (newServoLimit < servoLimit) ok = send(String(min((long)angle, newServoLimit)));
      if (!ok) return {500, notResponding};
      servoLimit = newServoLimit;
      resetAuto();
      autoUpdate(now);
      return {204, ""};
    }
    if (path == "/angle") command = String(min((long)servoLimit, command.toInt()));
    bool enableCalibrated = newLimits ? (calibratedAuto || stateAuto) : (path == "/mode" && value == "auto");
    bool ok = true;
    if (enableCalibrated && !calibratedAuto) ok = send("M");
    else if (!enableCalibrated && command.length()) ok = send(command);
    if (!ok) return {500, notResponding};
    if (newLimits) {
      hasLimits = true;
      limitOpen = open;
      limitClosed = closed;
      String flip;
      if (param("flip", flip) && flip == "1") reversedOpening = !reversedOpening;
    }
    if (newLimits || path == "/mode" || path == "/angle") {
      calibratedAuto = enableCalibrated;
      resetAuto();
    }
    if (path == "/mode" || path == "/angle") stateAuto = command == "A" && !calibratedAuto;
    if (calibratedAuto) autoUpdate(now);
    return {204, ""};
  }

  // Demo mode: straight to fully open or fully closed, outside Proximity.
  void demoMove(bool open) {
    if (!isConnected()) return;
    calibratedAuto = false;
    stateAuto = false;
    send(String(open != reversedOpening ? servoLimit : 0));
  }

  void endDemo(bool proximity, uint32_t now) {
    calibratedAuto = proximity;
    resetAuto();
    if (proximity) autoUpdate(now);
  }
};

Flower localFlower;
FlowerController flowers[2];

// ---------- flower 2's Wi-Fi link and the sensor schedule ----------
WiFiServer linkServer(FLOWER_LINK_PORT);
WiFiClient remote;
String remoteInbox;
bool remoteReady = false;  // flower 2 has said "PING READY"
uint32_t remoteLastData = 0;

enum Turn { LOCAL_TURN, REMOTE_TURN };
Turn sensorTurn = LOCAL_TURN;
bool waitingForRemote = false;
uint32_t pingSentAt = 0, nextPingAt = 0, lastLocalMeasure = 0;

// ---------- demo mode ----------
bool demoActive = false;
bool demoFirstOpens = true;
uint32_t demoLastStep = 0;
bool demoIncluded[2] = {false, false};
bool demoPreviousProximity[2] = {true, true};
uint32_t demoIdleMs = DEFAULT_DEMO_IDLE_MS;
uint32_t lastActivity = 0;
long approachReadings[2][APPROACH_READINGS];
int approachCount[2] = {0, 0};

int demoFlowerCount() { return flowers[1].hasTelemetry ? 2 : 1; }

// The flowers take turns: one opens while the other closes.
void demoStep(uint32_t now) {
  int count = demoFlowerCount();
  for (int i = 0; i < count; i++) flowers[i].demoMove(i == 0 ? demoFirstOpens : !demoFirstOpens);
  demoFirstOpens = !demoFirstOpens;
  demoLastStep = now;
}

void demoStart(uint32_t now) {
  if (demoActive) return;
  int count = demoFlowerCount();
  for (int i = 0; i < 2; i++) {
    demoIncluded[i] = i < count;
    demoPreviousProximity[i] = flowers[i].calibratedAuto;
  }
  demoFirstOpens = true;
  demoActive = true;
  demoStep(now);
}

// restore: each flower goes back to the mode it had before the demo.
void demoStop(uint32_t now) {
  if (!demoActive) return;
  demoActive = false;
  for (int i = 0; i < 2; i++) {
    if (demoIncluded[i]) flowers[i].endDemo(demoPreviousProximity[i], now);
  }
}

long demoStartsInMs(uint32_t now) {
  if (demoActive || !flowers[0].hasTelemetry) return -1;
  uint32_t idle = now - lastActivity;
  return idle >= demoIdleMs ? 0 : demoIdleMs - idle;
}

// Three readings in a row inside the range of the flower this sensor opens
// mean someone is there: that is activity, and it ends the demo.
void watchForApproach(int sensor, long cm, const FlowerController& driven, uint32_t now) {
  long* readings = approachReadings[sensor];
  if (approachCount[sensor] == APPROACH_READINGS) {
    memmove(readings, readings + 1, sizeof(long) * (APPROACH_READINGS - 1));
    approachCount[sensor]--;
  }
  readings[approachCount[sensor]++] = cm;
  if (approachCount[sensor] < APPROACH_READINGS) return;
  long farthest = max(driven.limitOpen, driven.limitClosed);
  for (int i = 0; i < APPROACH_READINGS; i++) {
    if (readings[i] < 0 || readings[i] >= farthest) return;
  }
  lastActivity = now;
  if (demoActive) {
    demoStop(now);
    Serial.printf("Someone approached flower %d: demo mode off\n", sensor + 1);
  }
}

void handleTelemetry(int index, const String& line, uint32_t now) {
  long cm;
  if (!flowers[index].readTelemetry(line, now, cm)) return;
  flowers[1 - index].readProximity(cm, now);
  watchForApproach(index, cm, flowers[1 - index], now);
}

void measureLocal(uint32_t now) {
  localFlower.measure();
  lastLocalMeasure = now;
  handleTelemetry(0, localFlower.telemetry(), millis());
}

void serviceLink(uint32_t now) {
  WiFiClient incoming = linkServer.accept();
  if (incoming) {
    if (remote.connected()) remote.stop();
    remote = incoming;
    remote.setNoDelay(true);
    remoteInbox = "";
    remoteReady = false;
    waitingForRemote = false;
    remoteLastData = now;
    remote.print("V" + String(DEFAULT_SERVO_SPEED) + " POLL LED\n");
    Serial.println("Flower 2 connected");
  }
  while (remote.connected() && remote.available()) {
    char c = remote.read();
    remoteLastData = now;
    if (c != '\n') {
      if (c != '\r' && remoteInbox.length() < 200) remoteInbox += c;
      continue;
    }
    String line = remoteInbox;
    remoteInbox = "";
    line.trim();
    if (line == "PING READY") {
      remoteReady = true;
    } else if (line == "PING DONE") {
      if (waitingForRemote) {
        waitingForRemote = false;
        sensorTurn = LOCAL_TURN;
        nextPingAt = now + SENSOR_GAP_MS;
      }
    } else {
      handleTelemetry(1, line, now);
    }
  }
  if (remote.connected() && now - remoteLastData > LINK_TIMEOUT_MS) remote.stop();
  if (!remote.connected() && remoteReady) {
    remoteReady = false;
    waitingForRemote = false;
    Serial.println("Flower 2 disconnected");
  }
}

// One sensor pings at a time with a quiet gap, so they never hear each other.
void scheduleSensors(uint32_t now) {
  if (!remoteReady) {
    if (now - lastLocalMeasure >= SENSOR_GAP_MS) measureLocal(now);
    return;
  }
  if (waitingForRemote) {
    if (now - pingSentAt >= PING_RETRY_MS) {
      waitingForRemote = false;  // lost reply: ask flower 2 again
      nextPingAt = now;
    }
    return;
  }
  if ((int32_t)(now - nextPingAt) < 0) return;
  if (sensorTurn == LOCAL_TURN) {
    measureLocal(now);
    sensorTurn = REMOTE_TURN;
    nextPingAt = millis() + SENSOR_GAP_MS;
  } else {
    remote.print("PING\n");
    waitingForRemote = true;
    pingSentAt = now;
  }
}

// ---------- Garden App profiles (server.js's createProfileHandler) ----------
struct Profile {
  bool used = false;
  String id;
  int flower = 0;
  String nameJson;   // already JSON-encoded
  String placeJson;  // already JSON-encoded
  String photoVersion;
  uint32_t lastSeen = 0;
  bool seenSinceBoot = false;
};
Profile profiles[2];
std::vector<String> removedIds;
const char* PROFILES_FILE = "/profiles.txt";
const char* UPLOAD_FILE = "/upload.tmp";

String photoPath(const String& id) { return "/p-" + id + ".jpg"; }

bool isRemoved(const String& id) {
  for (const String& removed : removedIds) {
    if (removed == id) return true;
  }
  return false;
}

Profile* findProfile(const String& id) {
  for (Profile& profile : profiles) {
    if (profile.used && profile.id == id) return &profile;
  }
  return nullptr;
}

// After a restart, a profile counts as recent for PROFILE_EXPIRY_MS.
bool profileExpired(const Profile& profile, uint32_t now) {
  return now - profile.lastSeen > PROFILE_EXPIRY_MS;
}

void deleteProfile(Profile& profile) {
  LittleFS.remove(photoPath(profile.id));
  profile = Profile();
}

void saveProfiles() {
  File file = LittleFS.open("/profiles.new", "w");
  if (!file) {
    Serial.println("Could not save profiles");
    return;
  }
  file.println("HB1");
  for (const String& id : removedIds) file.println("R " + id);
  for (const Profile& p : profiles) {
    if (!p.used) continue;
    file.printf("P %s %d %s\n", p.id.c_str(), p.flower, p.photoVersion.length() ? p.photoVersion.c_str() : "-");
    file.println(p.nameJson);
    file.println(p.placeJson);
  }
  file.close();
  LittleFS.remove(PROFILES_FILE);
  LittleFS.rename("/profiles.new", PROFILES_FILE);
}

void loadProfiles() {
  File file = LittleFS.open(PROFILES_FILE, "r");
  if (!file) return;
  if (file.readStringUntil('\n') != "HB1") return;
  int slot = 0;
  while (file.available()) {
    String line = file.readStringUntil('\n');
    if (line.startsWith("R ")) {
      removedIds.push_back(line.substring(2));
    } else if (line.startsWith("P ") && slot < 2) {
      Profile& p = profiles[slot++];
      int a = line.indexOf(' ', 2), b = line.indexOf(' ', a + 1);
      p.id = line.substring(2, a);
      p.flower = line.substring(a + 1, b).toInt();
      p.photoVersion = line.substring(b + 1);
      if (p.photoVersion == "-") p.photoVersion = "";
      p.nameJson = file.readStringUntil('\n');
      p.placeJson = file.readStringUntil('\n');
      p.used = true;
    }
  }
}

bool readProfileId(String text, String& id) {
  if (text.length() != 36) return false;
  text.toLowerCase();
  for (int i = 0; i < 36; i++) {
    char c = text[i];
    bool dash = i == 8 || i == 13 || i == 18 || i == 23;
    if (dash ? c != '-' : !isHexadecimalDigit(c)) return false;
  }
  id = text;
  return true;
}

// A small JSON reader for the profile body (the photo is taken out first).
struct JsonReader {
  const char* p;

  void ws() { while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++; }

  static bool hex4(const char* s, uint32_t& value) {
    value = 0;
    for (int i = 0; i < 4; i++) {
      char c = s[i];
      if (!isHexadecimalDigit(c)) return false;
      value = value * 16 + (isDigit(c) ? c - '0' : (tolower(c) - 'a' + 10));
    }
    return true;
  }

  static void appendUtf8(String& out, uint32_t cp) {
    if (cp < 0x80) {
      out += (char)cp;
    } else if (cp < 0x800) {
      out += (char)(0xC0 | (cp >> 6));
      out += (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
      out += (char)(0xE0 | (cp >> 12));
      out += (char)(0x80 | ((cp >> 6) & 0x3F));
      out += (char)(0x80 | (cp & 0x3F));
    } else {
      out += (char)(0xF0 | (cp >> 18));
      out += (char)(0x80 | ((cp >> 12) & 0x3F));
      out += (char)(0x80 | ((cp >> 6) & 0x3F));
      out += (char)(0x80 | (cp & 0x3F));
    }
  }

  bool str(String& out) {
    ws();
    if (*p != '"') return false;
    p++;
    out = "";
    while (*p != '"') {
      if (!*p || (uint8_t)*p < 0x20) return false;
      if (*p != '\\') {
        out += *p++;
        continue;
      }
      p++;
      switch (*p) {
        case '"': out += '"'; break;
        case '\\': out += '\\'; break;
        case '/': out += '/'; break;
        case 'b': out += '\b'; break;
        case 'f': out += '\f'; break;
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'u': {
          uint32_t cp, low;
          if (!hex4(p + 1, cp)) return false;
          p += 4;
          if (cp >= 0xD800 && cp <= 0xDBFF) {
            if (p[1] != '\\' || p[2] != 'u' || !hex4(p + 3, low) || low < 0xDC00 || low > 0xDFFF) return false;
            p += 6;
            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
          }
          appendUtf8(out, cp);
          break;
        }
        default: return false;
      }
      p++;
    }
    p++;
    return true;
  }

  bool number(String& raw, double& value) {
    ws();
    const char* start = p;
    if (*p == '-') p++;
    if (!isDigit(*p)) return false;
    while (isDigit(*p) || *p == '.' || *p == 'e' || *p == 'E' || *p == '+' || *p == '-') p++;
    raw = String(start).substring(0, p - start);
    char* end;
    value = strtod(raw.c_str(), &end);
    return *end == 0 && isfinite(value);
  }

  bool literal(const char* word) {
    ws();
    size_t n = strlen(word);
    if (strncmp(p, word, n) != 0) return false;
    p += n;
    return true;
  }

  bool skip() {
    ws();
    String text;
    double value;
    if (*p == '"') return str(text);
    if (*p == '{' || *p == '[') {
      char close = *p == '{' ? '}' : ']';
      bool object = *p == '{';
      p++;
      ws();
      if (*p == close) { p++; return true; }
      while (true) {
        if (object && (!str(text) || (ws(), *p++ != ':'))) return false;
        if (!skip()) return false;
        ws();
        if (*p == ',') { p++; continue; }
        if (*p == close) { p++; return true; }
        return false;
      }
    }
    if (*p == 't') return literal("true");
    if (*p == 'f') return literal("false");
    if (*p == 'n') return literal("null");
    return number(text, value);
  }

  // Walks an object's keys, calling onKey(key) to read each value.
  bool object(const std::function<bool(const String&)>& onKey) {
    ws();
    if (*p++ != '{') return false;
    ws();
    if (*p == '}') { p++; return true; }
    while (true) {
      String key;
      if (!str(key)) return false;
      ws();
      if (*p++ != ':') return false;
      if (!onKey(key)) return false;
      ws();
      if (*p == ',') { p++; continue; }
      if (*p == '}') { p++; return true; }
      return false;
    }
  }
};

// Streams a profile upload: the base64 photo goes straight to a file
// (hashed on the way), everything else is kept to parse afterwards.
struct ProfileUpload {
  String rest;
  bool tooBig = false, badPhoto = false;
  bool sawPhoto = false;
  size_t photoBytes = 0;
  uint8_t head[3] = {0, 0, 0};
  String photoVersion;

  int depth = 0;
  bool inString = false, escape = false, stringIsKey = false;
  bool afterColon = false;
  String key;
  bool inPhoto = false, photoEscape = false, photoDone = false;
  uint32_t bits = 0;
  int bitCount = 0;
  File file;
  mbedtls_sha256_context sha;
  uint8_t buffer[512];
  size_t buffered = 0;

  void flush() {
    if (!buffered) return;
    if (file.write(buffer, buffered) != buffered) badPhoto = true;
    mbedtls_sha256_update(&sha, buffer, buffered);
    buffered = 0;
  }

  void photoByte(uint8_t b) {
    if (photoBytes < 3) head[photoBytes] = b;
    photoBytes++;
    buffer[buffered++] = b;
    if (buffered == sizeof buffer) flush();
  }

  void photoChar(char c) {
    int v;
    if (c >= 'A' && c <= 'Z') v = c - 'A';
    else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
    else if (c >= '0' && c <= '9') v = c - '0' + 52;
    else if (c == '+') v = 62;
    else if (c == '/') v = 63;
    else if (c == '=') { photoDone = true; return; }
    else { badPhoto = true; return; }
    if (photoDone) { badPhoto = true; return; }
    bits = (bits << 6) | v;
    bitCount += 6;
    if (bitCount >= 8) {
      bitCount -= 8;
      photoByte((bits >> bitCount) & 0xFF);
    }
  }

  void startPhoto() {
    inPhoto = true;
    sawPhoto = true;
    file = LittleFS.open(UPLOAD_FILE, "w");
    if (!file) badPhoto = true;
    mbedtls_sha256_init(&sha);
    mbedtls_sha256_starts(&sha, 0);
  }

  void endPhoto() {
    inPhoto = false;
    flush();
    file.close();
    uint8_t digest[32];
    mbedtls_sha256_finish(&sha, digest);
    mbedtls_sha256_free(&sha);
    char hex[13];
    for (int i = 0; i < 6; i++) snprintf(hex + i * 2, 3, "%02x", digest[i]);
    photoVersion = hex;
    rest += "true";  // marks where the photo was
  }

  void feed(char c) {
    if (inPhoto) {
      if (photoEscape) {
        photoEscape = false;
        if (c == '/') photoChar('/');
        else badPhoto = true;
      } else if (c == '\\') {
        photoEscape = true;  // JSONEncoder writes "/" as "\/"
      } else if (c == '"') {
        endPhoto();
      } else if (!badPhoto) {
        photoChar(c);
      }
      return;
    }
    if (inString) {
      rest += c;
      if (escape) {
        escape = false;
      } else if (c == '\\') {
        escape = true;
      } else if (c == '"') {
        inString = false;
        stringIsKey = false;
        return;
      }
      if (stringIsKey) key += c;
    } else if (c == '"') {
      if (depth == 1 && afterColon && key == "photo") {
        afterColon = false;
        startPhoto();
        return;
      }
      rest += c;
      inString = true;
      stringIsKey = depth == 1 && !afterColon;
      if (stringIsKey) key = "";
      afterColon = false;
    } else {
      rest += c;
      if (c == '{' || c == '[') depth++;
      else if (c == '}' || c == ']') depth--;
      if (depth == 1 && c == ':') afterColon = true;
      else if (c != ' ' && c != '\n' && c != '\r' && c != '\t') afterColon = false;
    }
    if (rest.length() > 8192) tooBig = true;
  }
};

struct ParsedProfile {
  String nameJson, placeJson;
  int flower = 0;  // 0 = not given
  int photo = 0;   // 0 absent, 1 null, 2 present
};

void trimAscii(String& s) { s.trim(); }

bool parseProfile(const ProfileUpload& upload, ParsedProfile& out) {
  JsonReader json{upload.rest.c_str()};
  String name;
  bool hasName = false, hasPlace = false;
  bool ok = json.object([&](const String& key) {
    if (key == "name") {
      hasName = json.str(name);
      return hasName;
    }
    if (key == "flower") {
      String raw;
      double v;
      if (!json.number(raw, v) || (v != 1 && v != 2)) return false;
      out.flower = (int)v;
      return true;
    }
    if (key == "photo") {
      if (json.literal("null")) { out.photo = 1; return true; }
      if (upload.sawPhoto && json.literal("true")) { out.photo = 2; return true; }
      return false;
    }
    if (key == "place") {
      String idRaw, placeName, latRaw, lonRaw, extra;
      double id = NAN, lat = NAN, lon = NAN;
      bool hasPlaceName = false;
      bool placeOk = json.object([&](const String& placeKey) {
        if (placeKey == "id") return json.number(idRaw, id);
        if (placeKey == "name") return hasPlaceName = json.str(placeName);
        if (placeKey == "latitude") return json.number(latRaw, lat);
        if (placeKey == "longitude") return json.number(lonRaw, lon);
        if (placeKey == "admin1" || placeKey == "country") {
          String text;
          extra += ",\"" + placeKey + "\":";
          if (json.literal("null")) { extra += "null"; return true; }
          if (!json.str(text)) return false;
          appendJsonString(extra, text);
          return true;
        }
        return json.skip();
      });
      if (!placeOk || !hasPlaceName || isnan(id) || id != floor(id) || isnan(lat) || fabs(lat) > 90
          || isnan(lon) || fabs(lon) > 180) return false;
      out.placeJson = "{\"id\":" + idRaw + ",\"name\":";
      appendJsonString(out.placeJson, placeName);
      out.placeJson += ",\"latitude\":" + latRaw + ",\"longitude\":" + lonRaw + extra + "}";
      hasPlace = true;
      return true;
    }
    return json.skip();
  });
  if (!ok || !hasName || !hasPlace) return false;
  json.ws();
  if (*json.p) return false;
  trimAscii(name);
  int codePoints = 0, utf16 = 0;
  for (size_t i = 0; i < name.length(); i++) {
    uint8_t b = name[i];
    if ((b & 0xC0) == 0x80) continue;
    codePoints++;
    utf16 += b >= 0xF0 ? 2 : 1;
  }
  if (!codePoints || utf16 > 200 || codePoints > 100) return false;
  appendJsonString(out.nameJson, name);
  if (out.photo == 2 && (upload.badPhoto || upload.photoBytes < 3 || upload.head[0] != 0xFF
      || upload.head[1] != 0xD8 || upload.head[2] != 0xFF)) return false;
  return true;
}

// ---------- the web server ----------
httpd_handle_t http = nullptr;

const char* statusLine(int status) {
  switch (status) {
    case 200: return "200 OK";
    case 204: return "204 No Content";
    case 400: return "400 Bad Request";
    case 404: return "404 Not Found";
    case 405: return "405 Method Not Allowed";
    case 409: return "409 Conflict";
    case 410: return "410 Gone";
    case 413: return "413 Payload Too Large";
    default: return "500 Internal Server Error";
  }
}

esp_err_t reply(httpd_req_t* req, int status, const String& body = "",
                const char* type = "text/plain; charset=utf-8") {
  httpd_resp_set_status(req, statusLine(status));
  httpd_resp_set_type(req, type);
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, body.c_str(), body.length());
}

esp_err_t replyAsset(httpd_req_t* req, const uint8_t* data, size_t length, const char* type) {
  httpd_resp_set_type(req, type);
  httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, (const char*)data, length);
}

String requestPath(httpd_req_t* req) {
  String uri(req->uri);
  int query = uri.indexOf('?');
  return query < 0 ? uri : uri.substring(0, query);
}

String urlDecode(const char* text) {
  String out;
  for (const char* p = text; *p; p++) {
    if (*p == '+') {
      out += ' ';
    } else if (*p == '%' && isHexadecimalDigit(p[1]) && isHexadecimalDigit(p[2])) {
      char hex[3] = {p[1], p[2], 0};
      out += (char)strtol(hex, nullptr, 16);
      p += 2;
    } else {
      out += *p;
    }
  }
  return out;
}

struct Query {
  char text[512];
  bool present;
  explicit Query(httpd_req_t* req) {
    present = httpd_req_get_url_query_str(req, text, sizeof text) == ESP_OK;
    if (!present) text[0] = 0;
  }
  bool get(const char* key, String& out) const {
    char value[256];
    if (!present || httpd_query_key_value(text, key, value, sizeof value) != ESP_OK) return false;
    out = urlDecode(value);
    return true;
  }
  bool has(const char* key) const {
    String ignored;
    return get(key, ignored);
  }
};

esp_err_t handleRoot(httpd_req_t* req) {
  return replyAsset(req, INDEX_HTML_GZ, INDEX_HTML_GZ_LEN, "text/html; charset=utf-8");
}

esp_err_t handleUi(httpd_req_t* req) {
  String path = requestPath(req);
  if (path == "/ui/controls.js") return replyAsset(req, CONTROLS_JS_GZ, CONTROLS_JS_GZ_LEN, "text/javascript; charset=utf-8");
  if (path == "/ui/styles.css") return replyAsset(req, STYLES_CSS_GZ, STYLES_CSS_GZ_LEN, "text/css; charset=utf-8");
  return reply(req, 404, "Not found");
}

esp_err_t handleConnectionAddresses(httpd_req_t* req) {
  return reply(req, 200, "[\"http://" + WiFi.softAPIP().toString() + "\"]", "application/json");
}

void profileNamesJson(String& out) {
  out += '{';
  bool first = true;
  for (const Profile& p : profiles) {
    if (!p.used || !p.flower) continue;
    if (!first) out += ',';
    first = false;
    out += "\"" + String(p.flower) + "\":" + p.nameJson;
  }
  out += '}';
}

esp_err_t handleState(httpd_req_t* req) {
  Query query(req);
  String flower;
  bool second = query.get("flower", flower) && flower == "2";
  if (query.has("flower") && !second && flower != "1") return reply(req, 400, "Unknown flower.");
  String out;
  out.reserve(16384);
  {
    Locked lock;
    uint32_t now = millis();
    if (second && !flowers[1].hasTelemetry) return reply(req, 404, "Flower 2 is unavailable.");
    flowers[second ? 1 : 0].snapshotJson(out, now);
    out.remove(out.length() - 1);  // reopen the object to add the garden fields
    out += ",\"revision\":\"\"";
    if (!second && flowers[1].hasTelemetry) {
      out += ",\"flower2\":";
      flowers[1].snapshotJson(out, now);
    }
    out += ",\"ports\":[{\"path\":\"Flower 1 \xC2\xB7 this ESP32\",\"connected\":true,\"flowers\":[1]},"
           "{\"path\":\"Flower 2 \xC2\xB7 over Wi-Fi\",\"connected\":";
    out += remote.connected() ? "true" : "false";
    out += ",\"flowers\":[2]}],\"profileNames\":";
    profileNamesJson(out);
    out += ",\"demo\":";
    out += demoActive ? "true" : "false";
    long startsIn = demoStartsInMs(now);
    out += ",\"demoStartsInMs\":" + (startsIn < 0 ? String("null") : String(startsIn));
    out += ",\"demoDelaySeconds\":" + String(demoIdleMs / 1000) + "}";
  }
  return reply(req, 200, out, "application/json");
}

// Every control is a POST: /mode, /angle, /speed, /sensitivity, /servo-limit,
// /distance-limits, /demo and /demo-delay.
esp_err_t handleControl(httpd_req_t* req) {
  String path = requestPath(req);
  Query query(req);
  Reply result;
  {
    Locked lock;
    uint32_t now = millis();
    lastActivity = now;  // any control restarts the demo's idle timer
    if (path == "/demo-delay") {
      String value;
      long seconds;
      query.get("value", value);
      if (!parseWhole(value, seconds) || seconds < 1 || seconds > MAX_DEMO_IDLE_SECONDS) {
        result = {400, "Enter a whole number of seconds from 1 to " + String(MAX_DEMO_IDLE_SECONDS) + "."};
      } else {
        demoIdleMs = seconds * 1000;
        result = {204, ""};
      }
    } else if (path == "/demo") {
      String value;
      query.get("value", value);
      if (value == "on") { demoStart(now); result = {204, ""}; }
      else if (value == "off") { demoStop(now); result = {204, ""}; }
      else result = {400, "value must be on or off"};
    } else {
      // Choosing a mode or an angle for a flower ends the demo.
      if (path == "/mode" || path == "/angle") demoStop(now);
      String flower;
      bool hasFlower = query.get("flower", flower);
      if (hasFlower && flower == "2" && !flowers[1].hasTelemetry) {
        result = {404, "Flower 2 is unavailable."};
      } else if (hasFlower && flower != "1" && flower != "2") {
        result = {400, "Unknown flower."};
      } else {
        auto param = [&](const char* key, String& out) { return query.get(key, out); };
        result = flowers[hasFlower && flower == "2" ? 1 : 0].control(path, param, now);
      }
    }
  }
  return reply(req, result.status, result.text);
}

// GET /profiles?id=<caller>
esp_err_t handleProfileList(httpd_req_t* req) {
  Query query(req);
  String value, id;
  if (!query.get("id", value) || !readProfileId(value, id)) return reply(req, 400, "Invalid profile ID");
  if (isRemoved(id)) return reply(req, 410, "Removed from garden");
  uint32_t now = millis();
  if (Profile* caller = findProfile(id)) {
    caller->lastSeen = now;
    caller->seenSinceBoot = true;
  }
  String out = "[";
  bool first = true;
  for (int flower = 0; flower <= 2; flower++) {
    for (const Profile& p : profiles) {
      if (!p.used || p.flower != flower) continue;
      if (!first) out += ',';
      first = false;
      out += "{\"id\":\"" + p.id + "\",\"name\":" + p.nameJson + ",\"flower\":" + String(p.flower)
          + ",\"place\":" + p.placeJson + ",\"photoVersion\":"
          + (p.photoVersion.length() ? "\"" + p.photoVersion + "\"" : String("null")) + ",\"online\":"
          + (p.seenSinceBoot && now - p.lastSeen < PROFILE_ONLINE_MS ? "true" : "false") + "}";
    }
  }
  out += "]";
  return reply(req, 200, out, "application/json");
}

bool profileTarget(httpd_req_t* req, String& id, bool& photo) {
  String path = requestPath(req).substring(strlen("/profiles/"));
  photo = path.endsWith("/photo");
  if (photo) path.remove(path.length() - strlen("/photo"));
  return readProfileId(path, id);
}

// GET /profiles/<id>/photo
esp_err_t handleProfileGet(httpd_req_t* req) {
  String id;
  bool photo;
  if (!profileTarget(req, id, photo)) return reply(req, 400, "Invalid profile ID");
  if (!photo) return reply(req, 405, "Method not allowed");
  Profile* profile = findProfile(id);
  File file;
  if (profile && profile->photoVersion.length()) file = LittleFS.open(photoPath(id), "r");
  if (!file) return reply(req, 404, "Photo not found");
  httpd_resp_set_type(req, "image/jpeg");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  uint8_t chunk[2048];
  size_t n;
  while ((n = file.read(chunk, sizeof chunk)) > 0) {
    if (httpd_resp_send_chunk(req, (const char*)chunk, n) != ESP_OK) break;
  }
  file.close();
  return httpd_resp_send_chunk(req, nullptr, 0);
}

// DELETE /profiles/<id>[?by=<remover>]
esp_err_t handleProfileDelete(httpd_req_t* req) {
  String id;
  bool photo;
  if (!profileTarget(req, id, photo)) return reply(req, 400, "Invalid profile ID");
  if (photo) return reply(req, 405, "Method not allowed");
  Query query(req);
  String by;
  Profile* profile = findProfile(id);
  if (query.get("by", by)) {
    if (!profile) return reply(req, 404, "Profile not found");
    String remover;
    if (!readProfileId(by, remover) || remover == id || !findProfile(remover)) return reply(req, 400, "Invalid remover");
    if (!isRemoved(id)) removedIds.push_back(id);
  } else {
    for (size_t i = 0; i < removedIds.size(); i++) {
      if (removedIds[i] == id) { removedIds.erase(removedIds.begin() + i); break; }
    }
  }
  if (profile) deleteProfile(*profile);
  saveProfiles();
  return reply(req, 204);
}

// PUT /profiles/<id> with {"name", "place", "photo" (base64 JPEG), "flower"}
esp_err_t handleProfilePut(httpd_req_t* req) {
  String id;
  bool photo;
  if (!profileTarget(req, id, photo)) return reply(req, 400, "Invalid profile ID");
  if (photo) return reply(req, 405, "Method not allowed");
  if (isRemoved(id)) return reply(req, 410, "Removed from garden");
  size_t room = LittleFS.totalBytes() - LittleFS.usedBytes();
  if (req->content_len > PROFILE_BODY_LIMIT || req->content_len * 3 / 4 > room) {
    httpd_resp_set_hdr(req, "Connection", "close");
    return reply(req, 413, "Profile body too large");
  }

  ProfileUpload upload;
  char chunk[1024];
  size_t remaining = req->content_len;
  int timeouts = 0;
  while (remaining > 0) {
    int n = httpd_req_recv(req, chunk, min(remaining, sizeof chunk));
    if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 5) continue;
    if (n <= 0) {
      if (upload.inPhoto) upload.endPhoto();
      LittleFS.remove(UPLOAD_FILE);
      return ESP_FAIL;
    }
    remaining -= n;
    for (int i = 0; i < n && !upload.tooBig; i++) upload.feed(chunk[i]);
  }
  if (upload.inPhoto) {
    upload.endPhoto();
    upload.badPhoto = true;  // the photo string never ended
  }

  ParsedProfile parsed;
  if (upload.tooBig || !parseProfile(upload, parsed)) {
    LittleFS.remove(UPLOAD_FILE);
    return reply(req, 400, "Invalid profile");
  }

  // Same rules as server.js: each flower belongs to one profile.
  uint32_t now = millis();
  Profile* existing = findProfile(id);
  int flower = parsed.flower ? parsed.flower : (existing ? existing->flower : 0);
  if (flower) {
    for (Profile& other : profiles) {
      if (!other.used || other.id == id || other.flower != flower) continue;
      if (!profileExpired(other, now)) {
        LittleFS.remove(UPLOAD_FILE);
        return reply(req, 409, "Flower taken");
      }
      deleteProfile(other);
    }
  } else if (profiles[0].used && profiles[1].used) {
    Profile& oldest = profiles[0].lastSeen <= profiles[1].lastSeen ? profiles[0] : profiles[1];
    if (!profileExpired(oldest, now)) {
      LittleFS.remove(UPLOAD_FILE);
      return reply(req, 409, "Profile limit reached");
    }
    flower = oldest.flower;
    deleteProfile(oldest);
  } else {
    bool flowerOneTaken = false;
    for (const Profile& other : profiles) {
      if (other.used && other.flower == 1) flowerOneTaken = true;
    }
    flower = flowerOneTaken ? 2 : 1;
  }

  Profile* slot = findProfile(id);
  if (!slot) slot = !profiles[0].used ? &profiles[0] : !profiles[1].used ? &profiles[1] : nullptr;
  if (!slot) {
    LittleFS.remove(UPLOAD_FILE);
    return reply(req, 409, "Profile limit reached");
  }
  String path = photoPath(id);
  LittleFS.remove(path);
  if (parsed.photo == 2) LittleFS.rename(UPLOAD_FILE, path);
  else LittleFS.remove(UPLOAD_FILE);
  slot->used = true;
  slot->id = id;
  slot->flower = flower;
  slot->nameJson = parsed.nameJson;
  slot->placeJson = parsed.placeJson;
  slot->photoVersion = parsed.photo == 2 ? upload.photoVersion : "";
  slot->lastSeen = now;
  slot->seenSinceBoot = true;
  saveProfiles();
  return reply(req, 204);
}

void route(const char* uri, httpd_method_t method, esp_err_t (*handler)(httpd_req_t*)) {
  httpd_uri_t entry = {};
  entry.uri = uri;
  entry.method = method;
  entry.handler = handler;
  httpd_register_uri_handler(http, &entry);
}

void startWebServer() {
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.uri_match_fn = httpd_uri_match_wildcard;
  config.max_uri_handlers = 12;
  config.stack_size = 12288;
  config.max_open_sockets = 7;
  config.lru_purge_enable = true;
  if (httpd_start(&http, &config) != ESP_OK) {
    Serial.println("Could not start the web server");
    return;
  }
  route("/", HTTP_GET, handleRoot);
  route("/ui/*", HTTP_GET, handleUi);
  route("/state", HTTP_GET, handleState);
  route("/connection-addresses", HTTP_GET, handleConnectionAddresses);
  route("/profiles", HTTP_GET, handleProfileList);
  route("/profiles/*", HTTP_GET, handleProfileGet);
  route("/profiles/*", HTTP_PUT, handleProfilePut);
  route("/profiles/*", HTTP_DELETE, handleProfileDelete);
  route("/*", HTTP_POST, handleControl);
}

// ---------- setup and loop ----------
void setupRole() {
  gardenLock = xSemaphoreCreateMutex();
  localFlower.begin();

  flowers[0].send = [](const String& command) {
    localFlower.handleCommand(command);
    return true;
  };
  flowers[0].isConnected = [] { return true; };
  flowers[1].send = [](const String& command) {
    if (!remote.connected()) return false;
    remote.print(command + "\n");
    return true;
  };
  flowers[1].isConnected = [] { return (bool)remote.connected(); };

  if (LittleFS.begin(true)) loadProfiles();
  else Serial.println("Could not open flash storage: Garden App profiles will not be kept");

  WiFi.mode(WIFI_AP);
  WiFi.softAPConfig(HUB_IP, HUB_IP, IPAddress(255, 255, 255, 0));
  WiFi.softAP(WIFI_NAME, WIFI_PASSWORD, 1, 0, 8);  // channel 1, visible, up to 8 devices
  MDNS.begin(MDNS_NAME);
  MDNS.addService("http", "tcp", 80);
  linkServer.begin();
  linkServer.setNoDelay(true);
  startWebServer();
  lastActivity = millis();

  Serial.printf("Wi-Fi \"%s\" (password %s) is on.\n", WIFI_NAME, WIFI_PASSWORD);
  Serial.printf("Dashboard: http://%s or http://%s.local\n", WiFi.softAPIP().toString().c_str(), MDNS_NAME);
}

void loopRole() {
  {
    Locked lock;
    uint32_t now = millis();
    serviceLink(now);
    scheduleSensors(now);
    now = millis();
    flowers[0].autoUpdate(now);
    flowers[1].autoUpdate(now);
    if (demoActive && now - demoLastStep >= DEMO_STEP_MS) demoStep(now);
    if (!demoActive && flowers[0].hasTelemetry && now - lastActivity >= demoIdleMs) {
      demoStart(now);
      Serial.printf("Nobody nearby for %lu s: demo mode on\n", (unsigned long)(demoIdleMs / 1000));
    }
    localFlower.step(now);
  }
  delay(1);  // lets the web server and Wi-Fi tasks run
}
