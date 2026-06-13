/*
  Poli 2.0 — ESP32-B OLED Field Display
  GPS removed (hardware broken). Subscribes to two MQTT topics:
    - polyfarm/moisture-node-1/sensors  → moisture from ESP32-A
    - polyfarm/app/settings             → crop settings published from web app

  Button (GPIO33) cycles between 3 OLED screens.
  Screens:
    0 — Moisture %  + status + last-updated
    1 — Soil conditions (pH, temp, crop name)
    2 — Crop summary (crop + companion + pH ideal + fit score)

  Wiring (unchanged from previous firmware):
    OLED D0 (SCK)  → GPIO18   D1 (MOSI) → GPIO23
    OLED DC        → GPIO26   CS        → GPIO25   RES → GPIO27
    Button         → GPIO33 (other leg to GND)
    VCC → 3V3,  GND → GND
*/

#if !defined(ESP32)
#error "Select an ESP32 board."
#endif

#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// ── Config ────────────────────────────────────────────────────────────────────
const char*    WIFI_SSID        = "zaf";
const char*    WIFI_PASSWORD    = "12345678";
const char*    MQTT_HOST        = "broker.emqx.io";
const uint16_t MQTT_PORT        = 1883;
const char*    MOISTURE_TOPIC   = "polyfarm/moisture-node-1/sensors";
const char*    SETTINGS_TOPIC   = "polyfarm/app/settings";

// ── OLED ─────────────────────────────────────────────────────────────────────
const int OLED_WIDTH  = 128;
const int OLED_HEIGHT = 64;
const int OLED_DC     = 26;
const int OLED_RESET  = 27;
const int OLED_CS     = 25;

// ── Button ────────────────────────────────────────────────────────────────────
const uint8_t        BUTTON_PIN    = 33;
const unsigned long  DEBOUNCE_MS   = 60;

// ── Timing ────────────────────────────────────────────────────────────────────
const unsigned long MQTT_RETRY_MS = 3000;
const unsigned long WIFI_RETRY_MS = 500;
const unsigned long STALE_MS      = 60000;  // moisture stale after 60s

// ── Objects ───────────────────────────────────────────────────────────────────
WiFiClient       wifiClient;
PubSubClient     mqttClient(wifiClient);
Adafruit_SSD1306 display(OLED_WIDTH, OLED_HEIGHT, &SPI, OLED_DC, OLED_RESET, OLED_CS);

// ── State ─────────────────────────────────────────────────────────────────────
int          screenIndex     = 0;
float        hum_soil        = -1.0f;
unsigned long lastMoistureMs = 0;

float   sph           = -1.0f;
float   stemp         = -1.0f;
float   ph_ideal_lo   = -1.0f;
float   ph_ideal_hi   = -1.0f;
float   temp_ideal_lo = -1.0f;
float   temp_ideal_hi = -1.0f;
int     fit_score     = -1;
String  cropName      = "";
String  companionName = "";
bool    hasSettings   = false;

volatile bool buttonPressed = false;
unsigned long lastButtonMs  = 0;

// ── Button ISR ────────────────────────────────────────────────────────────────
void IRAM_ATTR onButton() {
  unsigned long now = millis();
  if (now - lastButtonMs > DEBOUNCE_MS) {
    buttonPressed = true;
    lastButtonMs = now;
  }
}

// ── Setup ─────────────────────────────────────────────────────────────────────
void setup() {
  Serial.begin(115200);
  delay(300);

  pinMode(BUTTON_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(BUTTON_PIN), onButton, FALLING);

  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    Serial.println(F("OLED init failed"));
    while (1) delay(100);
  }
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.display();

  mqttClient.setServer(MQTT_HOST, MQTT_PORT);
  mqttClient.setCallback(onMessage);
  mqttClient.setSocketTimeout(1);

  connectWiFi();
  drawScreen();
}

// ── Main loop ─────────────────────────────────────────────────────────────────
void loop() {
  ensureWiFi();
  ensureMqtt();
  mqttClient.loop();

  if (buttonPressed) {
    buttonPressed = false;
    screenIndex   = (screenIndex + 1) % 3;
    drawScreen();
  }
}

// ── WiFi ─────────────────────────────────────────────────────────────────────
void connectWiFi() {
  Serial.print(F("WiFi: "));
  Serial.println(WIFI_SSID);
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  unsigned long t = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t < 12000) {
    delay(WIFI_RETRY_MS);
    Serial.print('.');
  }
  Serial.println(WiFi.status() == WL_CONNECTED ? F(" connected") : F(" failed"));
}

void ensureWiFi() {
  if (WiFi.status() == WL_CONNECTED) return;
  static unsigned long lastAttempt = 0;
  unsigned long now = millis();
  if (now - lastAttempt < 5000) return;
  lastAttempt = now;
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
}

// ── MQTT ─────────────────────────────────────────────────────────────────────
void ensureMqtt() {
  if (mqttClient.connected()) return;
  static unsigned long lastAttempt = 0;
  unsigned long now = millis();
  if (now - lastAttempt < MQTT_RETRY_MS) return;
  lastAttempt = now;

  char idBuf[32];
  snprintf(idBuf, sizeof(idBuf), "polyfarm_oled_%08X", (unsigned)esp_random());

  if (mqttClient.connect(idBuf)) {
    Serial.println(F("MQTT connected"));
    mqttClient.subscribe(MOISTURE_TOPIC);
    mqttClient.subscribe(SETTINGS_TOPIC);
  }
}

void onMessage(char* topic, byte* payload, unsigned int length) {
  StaticJsonDocument<256> doc;
  if (deserializeJson(doc, payload, length) != DeserializationError::Ok) return;
  String t(topic);

  if (t == MOISTURE_TOPIC) {
    if (doc.containsKey("hum_soil")) {
      hum_soil       = doc["hum_soil"].as<float>();
      lastMoistureMs = millis();
      if (screenIndex == 0) drawScreen();
    }
  } else if (t == SETTINGS_TOPIC) {
    cropName      = doc["crop"]      | String("");
    companionName = doc["companion"] | String("");
    sph           = doc["ph"]        | -1.0f;
    stemp         = doc["temp"]      | -1.0f;
    fit_score     = doc["fit_score"] | -1;

    JsonArray phArr   = doc["ph_ideal"];
    JsonArray tmpArr  = doc["temp_ideal"];
    if (!phArr.isNull()  && phArr.size()  == 2) { ph_ideal_lo   = phArr[0];  ph_ideal_hi   = phArr[1]; }
    if (!tmpArr.isNull() && tmpArr.size() == 2) { temp_ideal_lo = tmpArr[0]; temp_ideal_hi = tmpArr[1]; }

    hasSettings = true;
    drawScreen();
  }
}

// ── Display ───────────────────────────────────────────────────────────────────
void drawScreen() {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  switch (screenIndex) {
    case 0: drawMoisture(); break;
    case 1: drawSoil();     break;
    case 2: drawCrop();     break;
  }

  // Screen indicator dots (bottom centre)
  for (int i = 0; i < 3; i++) {
    int cx = 56 + i * 8;
    if (i == screenIndex) display.fillCircle(cx, 62, 2, SSD1306_WHITE);
    else                  display.drawCircle(cx, 62, 2, SSD1306_WHITE);
  }

  display.display();
}

void drawMoisture() {
  bool stale = hum_soil < 0 || (millis() - lastMoistureMs > STALE_MS);

  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println(F("MOISTURE"));
  display.drawLine(0, 10, 128, 10, SSD1306_WHITE);

  if (stale) {
    display.setCursor(0, 18);
    display.println(F("No signal"));
    display.println(F("Check ESP32-A"));
    return;
  }

  display.setTextSize(2);
  display.setCursor(0, 14);
  display.print((int)hum_soil);
  display.print(F("%"));

  display.setTextSize(1);
  display.setCursor(0, 36);
  const char* status;
  if      (hum_soil >= 45 && hum_soil <= 80) status = "OK";
  else if (hum_soil < 30)                    status = "DRY";
  else if (hum_soil > 84)                    status = "WET";
  else                                        status = "WATCH";
  display.print(F("Status: "));
  display.println(status);

  unsigned long secs = (millis() - lastMoistureMs) / 1000;
  display.print(F("Updated: "));
  display.print(secs);
  display.println(F("s ago"));
}

void drawSoil() {
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println(F("SOIL CONDITIONS"));
  display.drawLine(0, 10, 128, 10, SSD1306_WHITE);

  if (!hasSettings) {
    display.setCursor(0, 18);
    display.println(F("Waiting for app..."));
    display.println(F("Use Sensor tab to"));
    display.println(F("publish settings"));
    return;
  }

  display.setCursor(0, 14);
  display.print(F("pH  "));
  if (sph >= 0) {
    display.print(sph, 1);
    bool ok = ph_ideal_lo >= 0 ? (sph >= ph_ideal_lo && sph <= ph_ideal_hi) : true;
    display.println(ok ? F("  OK") : F("  ADJUST"));
  } else {
    display.println(F("--"));
  }

  display.print(F("Temp "));
  if (stemp >= 0) {
    display.print((int)stemp);
    display.print(F("C"));
    bool ok = temp_ideal_lo >= 0 ? (stemp >= temp_ideal_lo && stemp <= temp_ideal_hi) : true;
    display.println(ok ? F("  OK") : F("  ADJUST"));
  } else {
    display.println(F("--"));
  }

  display.setCursor(0, 40);
  String cn = cropName.length() > 0 ? cropName : "--";
  if (cn.length() > 16) cn = cn.substring(0, 16);
  display.println(cn);
}

void drawCrop() {
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.println(F("CROP SUMMARY"));
  display.drawLine(0, 10, 128, 10, SSD1306_WHITE);

  if (!hasSettings) {
    display.setCursor(0, 18);
    display.println(F("Waiting for app..."));
    display.println(F("Use Sensor tab to"));
    display.println(F("publish settings"));
    return;
  }

  display.setCursor(0, 14);
  String cn = cropName.length() > 0 ? cropName : "--";
  if (cn.length() > 16) cn = cn.substring(0, 16);
  display.println(cn);

  display.print(F("+ "));
  String comp = companionName.length() > 0 ? companionName : "--";
  if (comp.length() > 14) comp = comp.substring(0, 14);
  display.println(comp);

  if (ph_ideal_lo >= 0) {
    display.print(F("pH: "));
    display.print(ph_ideal_lo, 1);
    display.print(F("-"));
    display.println(ph_ideal_hi, 1);
  }

  if (fit_score >= 0) {
    display.print(F("Fit: "));
    display.print(fit_score);
    display.println(F("%"));
  }
}
