#include <WiFi.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <DHTesp.h>
#include <Wire.h>
#include <Adafruit_BMP085.h>
#include "secrets.h"

#define WIFI_SSID "Wokwi-GUEST"
#define WIFI_PASSWORD ""
#define WIFI_CHANNEL 6

#define BACKEND_BASE_URL "https://companion-cooking-munich-sufficiently.trycloudflare.com"
#define SEND_INTERVAL_MS 5000

#define LED_PIN 2
#define DHT_PIN 15
#define POT_PIN 39
#define LDR_PIN 35
#define I2C_SDA 21
#define I2C_SCL 22

DHTesp dht;
Adafruit_BMP085 bmp;
bool bmpOk = false;
String authToken = "";

bool connectWiFi() {
  if (WiFi.status() == WL_CONNECTED) {
    return true;
  }

  Serial.print("Connecting to WiFi");
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD, WIFI_CHANNEL);

  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 20) {
    delay(500);
    Serial.print(".");
    attempts++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.print(" connected, IP: ");
    Serial.println(WiFi.localIP());
    return true;
  }

  Serial.println(" failed");
  return false;
}

// Sends a JSON POST. Returns the HTTP code (or a negative error code).
int postJson(const String &path, const String &body, bool withAuth, String &response) {
  WiFiClientSecure client;
  client.setInsecure();
  HTTPClient http;
  http.setTimeout(15000);

  if (!http.begin(client, String(BACKEND_BASE_URL) + path)) {
    response = "HTTP begin failed";
    return -1;
  }

  http.addHeader("Content-Type", "application/json");
  if (withAuth && authToken.length() > 0) {
    http.addHeader("Authorization", "Bearer " + authToken);
  }

  int code = http.POST(body);
  if (code > 0) {
    response = http.getString();
  } else {
    response = http.errorToString(code);
  }

  http.end();
  return code;
}

// Logs in with the throwaway account and stores the JWT.
bool loginToBackend() {
  String body = String("{\"email\":\"") + DEVICE_EMAIL +
                "\",\"password\":\"" + DEVICE_PASSWORD + "\"}";
  String resp;
  int code = postJson("/api/auth/login", body, false, resp);

  if (code != 200) {
    Serial.printf("Login failed: HTTP %d %s\n", code, resp.c_str());
    return false;
  }

  int start = resp.indexOf("\"token\":\"");
  if (start < 0) {
    Serial.println("Login response had no token");
    return false;
  }
  start += 9;
  int end = resp.indexOf('"', start);
  if (end < 0) {
    Serial.println("Token parse failed");
    return false;
  }

  authToken = resp.substring(start, end);
  Serial.println("Login OK, token received");
  return true;
}

void sendTelemetry(bool dhtOk, float temperature, float humidity,
                   int potValue, int lightLevel,
                   bool pressureOk, float pressureHpa) {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Telemetry skipped: no WiFi");
    return;
  }

  if (authToken.length() == 0 && !loginToBackend()) {
    return;
  }

  String body = String("{\"deviceId\":\"") + DEVICE_ID + "\"" +
                ",\"potentiometer\":" + potValue +
                ",\"lightIntensity\":" + lightLevel;
  if (dhtOk) {
    body += ",\"temperature\":" + String(temperature, 1);
    body += ",\"humidity\":" + String(humidity, 1);
  }
  if (pressureOk) {
    body += ",\"pressure\":" + String(pressureHpa, 2);
  }
  body += "}";

  String resp;
  int code = postJson("/api/telemetry", body, true, resp);

  // Token expired or rejected: log in again and retry once
  if (code == 401) {
    Serial.println("Token rejected, logging in again");
    authToken = "";
    if (loginToBackend()) {
      code = postJson("/api/telemetry", body, true, resp);
    }
  }

  Serial.printf("Telemetry POST -> HTTP %d\n", code);
  if (code != 201) {
    Serial.println(resp);
  }
}

void setup() {
  Serial.begin(115200);
  pinMode(LED_PIN, OUTPUT);
  dht.setup(DHT_PIN, DHTesp::DHT22);
  analogReadResolution(12);

  Wire.begin(I2C_SDA, I2C_SCL);
  bmpOk = bmp.begin();

  Serial.println("NexusFlow ESP32 Started");
  Serial.println(bmpOk ? "BMP180 ready" : "BMP180 not found");

  connectWiFi();
}

void loop() {
  static unsigned long lastSend = 0;
  static bool sentOnce = false;

  digitalWrite(LED_PIN, HIGH);

  if (WiFi.status() != WL_CONNECTED) {
    connectWiFi();
  }

  int potValue = analogRead(POT_PIN);
  int ldrRaw = analogRead(LDR_PIN);
  // The LDR module's AO voltage falls as light increases,
  // so invert it: higher lightLevel = brighter.
  int lightLevel = 4095 - ldrRaw;

  bool dhtOk = false;
  float temperature = 0;
  float humidity = 0;
  TempAndHumidity reading = dht.getTempAndHumidity();

  if (dht.getStatus() != DHTesp::ERROR_NONE) {
    Serial.printf("DHT22 read failed: %s\n", dht.getStatusString());
  } else {
    dhtOk = true;
    temperature = reading.temperature;
    humidity = reading.humidity;
    Serial.printf("Temperature: %.1f C | Humidity: %.1f %%\n", temperature, humidity);
  }

  Serial.printf("Potentiometer: %d | LDR raw: %d | Light level: %d\n",
                potValue, ldrRaw, lightLevel);

  if (!bmpOk) {
    bmpOk = bmp.begin();
  }

  bool pressureOk = false;
  float pressureHpa = 0;
  if (bmpOk) {
    pressureHpa = bmp.readPressure() / 100.0;
    pressureOk = true;
    Serial.printf("Pressure: %.2f hPa\n", pressureHpa);
  } else {
    Serial.println("BMP180 not available");
  }

  Serial.printf("WiFi: %s\n",
                WiFi.status() == WL_CONNECTED ? "connected" : "disconnected");

  if (!sentOnce || millis() - lastSend >= SEND_INTERVAL_MS) {
    sentOnce = true;
    lastSend = millis();
    sendTelemetry(dhtOk, temperature, humidity, potValue, lightLevel,
                  pressureOk, pressureHpa);
  }

  delay(1000);
  digitalWrite(LED_PIN, LOW);
  delay(1000);
}




