#pragma once
// Flower 2: joins flower 1's Wi-Fi and takes orders from it over a TCP
// connection, using the same text lines as the USB version. Without flower 1
// it keeps working on its own, following its own sensor.

Flower flower;
WiFiClient hub;
String inbox;
bool polled = false;  // flower 1 decides when this sensor may ping
unsigned long lastConnectTry = 0, lastHubData = 0, lastMeasure = 0, lastReport = 0;
unsigned long wifiLostSince = 0;

const unsigned long HUB_TIMEOUT_MS = 5000;

void sendLine(const String& line) {
  hub.print(line);
  hub.print('\n');
}

void handleLine(String line) {
  line.trim();
  // Flower 1's first command says it schedules the sensor pings.
  if (line.startsWith("V") && line.endsWith(" LED")) {
    polled = line.endsWith(" POLL LED");
    line.remove(line.length() - 4);
    if (polled) line.remove(line.length() - 5);
  }
  if (line == "PING") {
    if (polled) {
      flower.measure();
      sendLine(flower.telemetry());
      sendLine("PING DONE");
    }
  } else {
    flower.handleCommand(line);
  }
}

void setupRole() {
  flower.begin();
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_NAME, WIFI_PASSWORD);
  Serial.printf("Flower 2: joining Wi-Fi \"%s\"\n", WIFI_NAME);
}

void loopRole() {
  unsigned long now = millis();

  // Keep trying to reach flower 1's Wi-Fi.
  if (WiFi.status() != WL_CONNECTED) {
    if (!wifiLostSince) wifiLostSince = now;
    if (now - wifiLostSince > 10000) {
      wifiLostSince = now;
      WiFi.disconnect();
      WiFi.begin(WIFI_NAME, WIFI_PASSWORD);
    }
  } else {
    wifiLostSince = 0;
  }

  if (!hub.connected()) {
    if (polled) Serial.println("Flower 2: lost flower 1, running on its own");
    polled = false;
    if (WiFi.status() == WL_CONNECTED && now - lastConnectTry > 2000) {
      lastConnectTry = now;
      if (hub.connect(HUB_IP, FLOWER_LINK_PORT, 300)) {
        hub.setNoDelay(true);
        inbox = "";
        lastHubData = now;
        Serial.println("Flower 2: connected to flower 1");
      }
    }
  }

  while (hub.connected() && hub.available()) {
    char c = hub.read();
    lastHubData = now;
    if (c == '\n') {
      handleLine(inbox);
      inbox = "";
    } else if (c != '\r' && inbox.length() < 200) {
      inbox += c;
    }
  }
  if (hub.connected() && now - lastHubData > HUB_TIMEOUT_MS) hub.stop();

  // On its own (or before flower 1 takes over): measure every 60 ms.
  if (!polled && now - lastMeasure >= 60) {
    lastMeasure = now;
    flower.measure();
  }
  flower.step(millis());

  if (hub.connected() && now - lastReport >= 100) {
    lastReport = now;
    sendLine(polled ? String("PING READY") : flower.telemetry());
  }
}
