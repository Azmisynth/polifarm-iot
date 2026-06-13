/*
  Poli 2.0 — ESP32-A Moisture Node
  Reads soil moisture and publishes to MQTT every 10 seconds.
  No GPS, no display. One per field zone.

  Wiring:
    Capacitive soil sensor AO → GPIO34
    Capacitive soil sensor DO → GPIO23
    Sensor VCC → 3V3,  GND → GND

  MQTT topic:  polyfarm/moisture-node-1/sensors
  Payload:     {"device_id":"moisture-node-1","timestamp":"uptime-Xs","hum_soil":62}

  Update before flashing: WIFI_SSID, WIFI_PASSWORD
  Optional: change DEVICE_ID and MQTT_TOPIC_SENSORS to match your device name.
*/

#if !defined(ESP32)
#error "Select an ESP32 board before compiling."
#endif

#include <WiFi.h>
#include <PubSubClient.h>

// ── Config ───────────────────────────────────────────────────────────────────
const char*    WIFI_SSID          = "zaf";
const char*    WIFI_PASSWORD      = "12345678";
const char*    MQTT_HOST          = "broker.emqx.io";
const uint16_t MQTT_PORT          = 1883;
const char*    DEVICE_ID          = "moisture-node-1";
const char*    MQTT_TOPIC_SENSORS = "polyfarm/moisture-node-1/sensors";

// ── Moisture sensor pins & calibration ───────────────────────────────────────
const uint8_t SOIL_AO_PIN  = 34;     // AO → analog percentage (ADC1)
const uint8_t SOIL_DO_PIN  = 23;     // DO → digital dry/wet threshold
const int     SOIL_DRY_RAW = 3200;   // ADC reading in dry air — calibrate for your sensor
const int     SOIL_WET_RAW = 1300;   // ADC reading submerged — calibrate for your sensor

// ── Timing ───────────────────────────────────────────────────────────────────
const unsigned long PUBLISH_INTERVAL_MS = 10000;
const unsigned long WIFI_RETRY_MS       = 500;
const unsigned long MQTT_RETRY_MS       = 3000;

WiFiClient   wifiClient;
PubSubClient mqttClient(wifiClient);
unsigned long lastPublishMs     = 0;
unsigned long lastMqttAttemptMs = 0;

// ── Setup ────────────────────────────────────────────────────────────────────
void setup() {
  Serial.begin(115200);
  delay(300);
  pinMode(SOIL_AO_PIN, INPUT);
  pinMode(SOIL_DO_PIN, INPUT);
  analogReadResolution(12);
  analogSetPinAttenuation(SOIL_AO_PIN, ADC_11db);
  mqttClient.setServer(MQTT_HOST, MQTT_PORT);
  mqttClient.setSocketTimeout(1);
  connectWiFi();
}

// ── Main loop ────────────────────────────────────────────────────────────────
void loop() {
  ensureWiFi();
  ensureMqtt();
  mqttClient.loop();
  unsigned long now = millis();
  if (now - lastPublishMs >= PUBLISH_INTERVAL_MS) {
    lastPublishMs = now;
    publishMoisture();
  }
}

// ── WiFi ─────────────────────────────────────────────────────────────────────
void connectWiFi() {
  Serial.print(F("WiFi: "));
  Serial.println(WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  while (WiFi.status() != WL_CONNECTED) {
    delay(WIFI_RETRY_MS);
    Serial.print('.');
  }
  Serial.print(F("\nIP: "));
  Serial.println(WiFi.localIP());
}

void ensureWiFi() {
  if (WiFi.status() == WL_CONNECTED) return;
  Serial.println(F("WiFi lost — reconnecting..."));
  WiFi.disconnect();
  connectWiFi();
}

// ── MQTT ─────────────────────────────────────────────────────────────────────
void ensureMqtt() {
  if (mqttClient.connected()) return;
  unsigned long now = millis();
  if (now - lastMqttAttemptMs < MQTT_RETRY_MS) return;
  lastMqttAttemptMs = now;
  String id = "poli-moist-";
  id += String((uint32_t)ESP.getEfuseMac(), HEX);
  id += "-";
  id += String(random(0xffff), HEX);
  if (mqttClient.connect(id.c_str())) {
    Serial.println(F("MQTT connected."));
  } else {
    Serial.print(F("MQTT failed rc="));
    Serial.println(mqttClient.state());
  }
}

// ── Sensor ───────────────────────────────────────────────────────────────────
int readSoilPercent() {
  long sum = 0;
  for (int i = 0; i < 10; i++) {
    sum += analogRead(SOIL_AO_PIN);
    delay(5);
  }
  int raw = sum / 10;
  return constrain(map(raw, SOIL_DRY_RAW, SOIL_WET_RAW, 0, 100), 0, 100);
}

void publishMoisture() {
  int  pct      = readSoilPercent();
  bool dryAlert = digitalRead(SOIL_DO_PIN) == HIGH;  // HIGH = soil is dry (above threshold pot)
  char payload[160];
  snprintf(payload, sizeof(payload),
    "{\"device_id\":\"%s\",\"timestamp\":\"uptime-%lus\",\"hum_soil\":%d,\"dry_alert\":%s}",
    DEVICE_ID, millis() / 1000UL, pct, dryAlert ? "true" : "false");
  bool ok = mqttClient.publish(MQTT_TOPIC_SENSORS, payload);
  Serial.print(F("Moisture "));
  Serial.print(pct);
  Serial.print(F("% dry_alert="));
  Serial.print(dryAlert);
  Serial.print(F(" — MQTT "));
  Serial.println(ok ? F("sent") : F("FAILED"));
}
