// Homebloom on two ESP32s, without a computer.
//
// Flower 1 makes its own Wi-Fi network and runs the dashboard and everything
// server.js does on the Mac. Flower 2 joins that Wi-Fi and takes its orders
// from flower 1. Phones and laptops join the same Wi-Fi and open
//   http://192.168.4.1   (or http://homebloom.local)
//
// Upload this sketch to both boards. Change ONLY this line before each upload:
#define THIS_FLOWER 1  // 1 = flower 1 (Wi-Fi + dashboard), 2 = flower 2
//
// Wiring, the same on both flowers (see flower.h):
//   Servo signal GPIO 13, NeoPixel DIN GPIO 26,
//   HC-SR04 Trig GPIO 32, Echo GPIO 33 (through a 1k / 2k voltage divider),
//   HC-SR04 VCC to VIN (5 V), GND to GND.
//
// Libraries: ESP32Servo (Kevin Harrington), Adafruit NeoPixel.
// Board: "ESP32 Dev Module". Tools > Partition Scheme: "Huge APP (3MB No OTA/1MB SPIFFS)".
//
// The dashboard pages are built into dashboard_assets.h. After changing
// index.html or ui/, run `npm run build:esp32` and upload flower 1 again.

#include <vector>
#include <WiFi.h>
#include <Adafruit_NeoPixel.h>
#include <ESP32Servo.h>

const char* WIFI_NAME = "Homebloom";
const char* WIFI_PASSWORD = "homebloom";  // at least 8 characters
const char* MDNS_NAME = "homebloom";      // http://homebloom.local
const IPAddress HUB_IP(192, 168, 4, 1);
const uint16_t FLOWER_LINK_PORT = 3333;   // flower 2 talks to flower 1 here

#include "flower.h"
#if THIS_FLOWER == 1
#include "hub.h"
#elif THIS_FLOWER == 2
#include "remote.h"
#else
#error "Set THIS_FLOWER to 1 or 2"
#endif

void setup() {
  Serial.begin(115200);
  Serial.printf("\nHomebloom: flower %d\n", THIS_FLOWER);
  setupRole();
}

void loop() {
  loopRole();
}
