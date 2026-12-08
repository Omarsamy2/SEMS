#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <math.h>

//SYSTEM SETTINGS

#define CHANNELS 3

const char* WIFI_SSID = "YOUR_WIFI";
const char* WIFI_PASSWORD = "YOUR_PASSWORD";

//Enter IP Address of host machine
const char* CONFIG_URL = "http://YOUR_SERVER/api/config";
const char* READINGS_URL = "http://YOUR_SERVER/api/log";

const char* RESET_TOKEN =
  "CHANGE_THIS_SECRET";

// GPIO assignment
const int voltagePins[CHANNELS] = {
  34, 33, 32
};

const int currentPins[CHANNELS] = {
  35, 36, 39
};

const int relayPins[CHANNELS] = {
  25, 26, 27
};

// Change if your relay driver is active LOW.
const int RELAY_ON = HIGH;
const int RELAY_OFF = LOW;

//Channel Configuration

struct ChannelConfig {

  float R1;
  float R2;

  float shuntOhms;
  float amplifierGain;
  float zeroVoltage;

  float maxCurrent;
  float maxPower;

  // Conservative power reservation for startup.
  float startupPower;

  float maxVoltage;

  int priority;
  float operatingVoltage;
};

ChannelConfig cfg[CHANNELS];

// Global limits
float systemMaxPower = 100.0;
float systemMaxCurrent = 10.0;

// Maximum configured operating voltage.
// Must be set to match the actual supply.
float systemMaxVoltage = 24.0;

//CHANNEL STATE

struct ChannelState {

  float voltage = 0;
  float current = 0;
  float power = 0;

  bool enabled = false;
  bool fault = false;

  String faultReason = "NONE";
};

ChannelState ch[CHANNELS];

bool systemFault = false;
bool configurationValid = false;

//Timers

unsigned long lastMeasurement = 0;
unsigned long lastLog = 0;
unsigned long lastConfig = 0;
unsigned long lastActivation = 0;

unsigned long channelEnabledAt[CHANNELS] = {0, 0, 0};

const unsigned long MEASURE_INTERVAL = 250;
const unsigned long LOG_INTERVAL = 5000;
const unsigned long CONFIG_INTERVAL = 30000;

const unsigned long STARTUP_SETTLE_MS = 1000;
const unsigned long STARTUP_GAP_MS = 1500;

//ADC

const float ADC_REFERENCE = 3.3;
const int ADC_MAX = 4095;
const float VOLTAGE_TOLERANCE_PERCENT = 10.0;

//Default Configurations

void loadDefaults() {

  for (int i = 0; i < CHANNELS; i++) {

    cfg[i].operatingVoltage = 12.0;

    cfg[i].R1 = 10000.0;
    cfg[i].R2 = 4700.0;

    cfg[i].shuntOhms = 0.01;
    cfg[i].amplifierGain = 50.0;
    cfg[i].zeroVoltage = 0.0;

    cfg[i].maxCurrent = 3.0;
    cfg[i].maxPower = 30.0;

    cfg[i].startupPower = 10.0;

    cfg[i].maxVoltage = 24.0;

    cfg[i].priority = i + 1;
  }
}

//Relay Control

void relayOff(int i) {

  digitalWrite(relayPins[i], RELAY_OFF);

  ch[i].enabled = false;
  channelEnabledAt[i] = 0;
}

void relayOn(int i) {

  digitalWrite(relayPins[i], RELAY_ON);

  ch[i].enabled = true;
  channelEnabledAt[i] = millis();
}

void allRelaysOff() {

  for (int i = 0; i < CHANNELS; i++) {
    relayOff(i);
  }
}

//ADC Reading

float readADC(int pin) {

  uint32_t total = 0;

  const int samples = 16;

  for (int i = 0; i < samples; i++) {

    total += analogRead(pin);

    delayMicroseconds(200);
  }

  float average = (float)total / samples;

  return average * ADC_REFERENCE / ADC_MAX;
}

//Voltage Measurement

float readVoltage(int i) {

  float adcVoltage = readADC(voltagePins[i]);

  return adcVoltage *
    ((cfg[i].R1 + cfg[i].R2) / cfg[i].R2);
}

//Current Measurement

float readCurrent(int i) {

  float amplifierVoltage =
    readADC(currentPins[i]);

  float amplifierOffset =
    cfg[i].zeroVoltage;

  float shuntVoltage =
    (amplifierVoltage - amplifierOffset) /
    cfg[i].amplifierGain;

  float current =
    shuntVoltage / cfg[i].shuntOhms;

  // Small zero-current noise suppression.
  if (fabs(current) < 0.03) {
    current = 0;
  }

  return current;
}

//Measure all channels

void measureAll() {

  for (int i = 0; i < CHANNELS; i++) {

    ch[i].voltage = readVoltage(i);

    ch[i].current = readCurrent(i);

    ch[i].power =
      ch[i].voltage * ch[i].current;
  }
}

//Power Calculations

float getTotalPower() {

  float total = 0;

  for (int i = 0; i < CHANNELS; i++) {

    if (ch[i].enabled) {
      total += ch[i].power;
    }
  }

  return total;
}

float getTotalCurrent() {

  float total = 0;

  for (int i = 0; i < CHANNELS; i++) {

    if (ch[i].enabled) {
      total += fabs(ch[i].current);
    }
  }

  return total;
}

float getReservedPower() {

  float reserved = getTotalPower();

  for (int i = 0; i < CHANNELS; i++) {

    if (!ch[i].enabled && !ch[i].fault) {
      // This function is used for budget
      // planning separately during activation.
    }
  }

  return reserved;
}

//Fault Management

void tripChannel(int i, const String& reason) {

  relayOff(i);

  ch[i].fault = true;
  ch[i].faultReason = reason;

  Serial.printf(
    "CHANNEL %d FAULT: %s\n",
    i + 1,
    reason.c_str()
  );
}

void tripSystem(const String& reason) {

  allRelaysOff();

  systemFault = true;

  for (int i = 0; i < CHANNELS; i++) {

    ch[i].fault = true;
    ch[i].faultReason = reason;
  }

  Serial.println("SYSTEM FAULT: " + reason);
}

//Sensor Validation

bool sensorsValid(int i) {

  if (!isfinite(ch[i].voltage) ||
      !isfinite(ch[i].current) ||
      !isfinite(ch[i].power)) {
    return false;
  }

  if (ch[i].voltage < 0 ||
      ch[i].current < -0.1) {
    return false;
  }

  return true;
}

//Configuration Validation

bool validateConfig() {

  if (systemMaxPower <= 0 ||
      systemMaxCurrent <= 0 ||
      systemMaxVoltage <= 0) {
    return false;
  }

  for (int i = 0; i < CHANNELS; i++) {

    if (cfg[i].R1 <= 0 ||
        cfg[i].R2 <= 0 ||
        cfg[i].shuntOhms <= 0 ||
        cfg[i].amplifierGain <= 0 ||
        cfg[i].maxCurrent <= 0 ||
        cfg[i].maxPower <= 0 ||
        cfg[i].startupPower < 0 ||
        cfg[i].operatingVoltage <= 0 ||
        cfg[i].maxVoltage <= 0 ||
        cfg[i].operatingVoltage > cfg[i].maxVoltage ||
        cfg[i].priority < 1 ||
        cfg[i].priority > CHANNELS) {

      return false;
    }

    if (cfg[i].zeroVoltage < 0 ||
        cfg[i].zeroVoltage >= ADC_REFERENCE) {
      return false;
    }

    if (cfg[i].operatingVoltage <= 0 || cfg[i].operatingVoltage > systemMaxVoltage ||
        cfg[i].operatingVoltage > cfg[i].maxVoltage) {
      return false;
    }

    if (cfg[i].priority < 1 || cfg[i].priority > 3) {
      return false;
    }

    float dividerRatio =
      cfg[i].R2 / (cfg[i].R1 + cfg[i].R2);

    if (dividerRatio <= 0 ||
        dividerRatio > 1) {
      return false;
    }

    if (cfg[i].maxVoltage > systemMaxVoltage ||
        cfg[i].startupPower > systemMaxPower) {
      return false;
    }
  }

  return true;
}

//Wifi Setup

void connectWiFi() {

  WiFi.mode(WIFI_STA);

  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  unsigned long start = millis();

  while (WiFi.status() != WL_CONNECTED &&
         millis() - start < 15000) {

    delay(250);
  }

  Serial.println(
    WiFi.status() == WL_CONNECTED ?
    "WiFi connected" : "WiFi unavailable"
  );
}

//Fetch Remote Data

bool fetchConfiguration() {

  if (WiFi.status() != WL_CONNECTED) {
    return false;
  }

  HTTPClient http;

  http.begin(CONFIG_URL);

  int status = http.GET();

  if (status != 200) {

    http.end();

    return false;
  }

  String payload = http.getString();

  http.end();

  StaticJsonDocument<2048> doc;

  if (deserializeJson(doc, payload)) {
    return false;
  }

  // Do not activate loads until the complete
  // configuration has passed validation.

  if (!doc["maxPower"].is<float>() ||
      doc["maxPower"].as<float>() <= 0) {
    Serial.println("Configuration missing/invalid maxPower");
    return false;
  }

  float newMaxPower = doc["maxPower"].as<float>();

  // Temporary configuration
  ChannelConfig temp[CHANNELS];

  for (int i = 0; i < CHANNELS; i++) {

    temp[i] = cfg[i];

    String key = "channel" + String(i + 1);

    if (!doc[key].is<JsonObject>()) {
        return false;
    }

    JsonObject item = doc[key];

    // Both user inputs are required
    if (!item["operatingVoltage"].is<float>() ||
        item["operatingVoltage"].as<float>() <= 0 ||
        !item["priority"].is<int>()) {
      Serial.println("Configuration missing/invalid operatingVoltage or priority");
      return false;
    }

    temp[i].operatingVoltage = item["operatingVoltage"].as<float>();

    temp[i].priority = item["priority"].as<int>();
  }

  ChannelConfig previous[CHANNELS];

  for (int i = 0; i < CHANNELS; i++) {
    previous[i] = cfg[i];
    cfg[i] = temp[i];
  }

  float oldPower = systemMaxPower;

  systemMaxPower = newMaxPower;

  if (!validateConfig()) {

    for (int i = 0; i < CHANNELS; i++) {
      cfg[i] = previous[i];
    }

    systemMaxPower = oldPower;
    systemMaxCurrent = oldCurrent;
    systemMaxVoltage = oldVoltage;

    Serial.println("Rejected invalid configuration");

    return false;
  }

  Serial.println("Configuration accepted");

  return true;
}

//Priority Sort

void sortPriority(int order[]) {

  for (int i = 0; i < CHANNELS; i++) {
    order[i] = i;
  }

  for (int i = 0; i < CHANNELS - 1; i++) {

    for (int j = i + 1; j < CHANNELS; j++) {

      if (cfg[order[j]].priority <
          cfg[order[i]].priority) {

        int temp = order[i];

        order[i] = order[j];
        order[j] = temp;
      }
    }
  }
}

//Safe Channel Activation

bool canStartChannel(int i) {

  if (systemFault ||
      !configurationValid ||
      ch[i].fault ||
      ch[i].enabled) {
    return false;
  }

  if (WiFi.status() != WL_CONNECTED) {
    return false;
  }

  float reservedPower =
    getTotalPower() + cfg[i].startupPower;

  if (reservedPower > systemMaxPower) {
    return false;
  }

  return true;
}

void activateNextChannel() {

  if (systemFault || !configurationValid) {
    return;
  }

  if (millis() - lastActivation < STARTUP_GAP_MS) {
    return;
  }

  int order[CHANNELS];

  sortPriority(order);

  for (int n = 0; n < CHANNELS; n++) {

    int i = order[n];

    if (!canStartChannel(i)) {
      continue;
    }

    Serial.printf(
      "Starting channel %d\n",
      i + 1
    );

    relayOn(i);

    lastActivation = millis();

    // Start only one channel per call.
    return;
  }
}

//Runtime Protection

void protectionCheck() {

  float totalPower = getTotalPower();
  float totalCurrent = getTotalCurrent();

  if (totalPower > systemMaxPower) {

    tripSystem("TOTAL POWER LIMIT");

    return;
  }

  if (totalCurrent > systemMaxCurrent) {

    tripSystem("TOTAL CURRENT LIMIT");

    return;
  }

  for (int i = 0; i < CHANNELS; i++) {

    if (!ch[i].enabled) {
      continue;
    }

    if (!sensorsValid(i)) {

      tripSystem("INVALID SENSOR READING");

      return;
    }

    float minimumOperatingVoltage =
      cfg[i].operatingVoltage *
      (1.0 - VOLTAGE_TOLERANCE_PERCENT / 100.0);

    float maximumOperatingVoltage =
      cfg[i].operatingVoltage *
      (1.0 + VOLTAGE_TOLERANCE_PERCENT / 100.0);

    if (maximumOperatingVoltage > cfg[i].maxVoltage) {
      maximumOperatingVoltage = cfg[i].maxVoltage;
    }

    if (maximumOperatingVoltage > systemMaxVoltage) {
      maximumOperatingVoltage = systemMaxVoltage;
    }

    bool startupSettled = (millis() - channelEnabledAt[i]) >= STARTUP_SETTLE_MS;


    if (startupSettled &&
        ch[i].voltage < minimumOperatingVoltage) {
      tripChannel(i, "UNDERVOLTAGE");
      continue;
    }

    if (ch[i].voltage > maximumOperatingVoltage) {
      tripChannel(i, "OVERVOLTAGE");
      continue;
    }

    if (ch[i].current > cfg[i].maxCurrent) {

      tripChannel(i, "OVERCURRENT");

      continue;
    }

    if (ch[i].power > cfg[i].maxPower) {

      tripChannel(i, "CHANNEL POWER LIMIT");

      continue;
    }
  }
}

//Cloud Logging

void pushLog() {

  if (WiFi.status() != WL_CONNECTED) {
    return;
  }

  HTTPClient http;

  http.begin(READINGS_URL);

  http.addHeader(
    "Content-Type",
    "application/json"
  );

  StaticJsonDocument<2048> doc;

  doc["source"] = "hardware";

  JsonArray loads = doc.createNestedArray("loads");

  for (int i = 0; i < CHANNELS; i++) {

    JsonObject item = loads.createNestedObject();

    item["id"] = i + 1;
    item["voltage"] = ch[i].voltage;
    item["current"] = ch[i].current;
    item["watts"] = ch[i].power;
    item["enabled"] = ch[i].enabled;
  }

  String payload;
  serializeJson(doc, payload);

  int result = http.POST(payload);

  Serial.printf("Readings upload: HTTP %d", result);

  if (result > 0) {
    String response = http.getString();
    if (response.length() > 0) {
      Serial.println(response);
    }
  }

  http.end();
}

//Serial Monitor

void printStatus() {

  for (int i = 0; i < CHANNELS; i++) {

    Serial.printf(
      "CH%d | %.2f V | %.2f A | %.2f W | Relay:%d | Fault:%d\n",
      i + 1,
      ch[i].voltage,
      ch[i].current,
      ch[i].power,
      ch[i].enabled,
      ch[i].fault
    );
  }

  Serial.printf(
    "TOTAL: %.2f W | %.2f A\n",
    getTotalPower(),
    getTotalCurrent()
  );
}

//Main Setup

void setup() {

  Serial.begin(115200);

  // Set output latches to OFF before enabling outputs.
  for (int i = 0; i < CHANNELS; i++) {

    digitalWrite(relayPins[i], RELAY_OFF);

    pinMode(relayPins[i], OUTPUT);

    relayOff(i);
  }

  analogReadResolution(12);

  analogSetPinAttenuation(
    34, ADC_11db
  );

  analogSetPinAttenuation(33, ADC_11db);
  analogSetPinAttenuation(32, ADC_11db);
  analogSetPinAttenuation(35, ADC_11db);
  analogSetPinAttenuation(36, ADC_11db);
  analogSetPinAttenuation(39, ADC_11db);

  loadDefaults();

  connectWiFi();

  if (WiFi.status() == WL_CONNECTED) {
    configurationValid = fetchConfiguration();
  }

  // No remote configuration = no automatic activation.
  allRelaysOff();

  Serial.println("Controller initialized");
}

//Main Loop

void loop() {

  unsigned long now = millis();

  // Configuration refresh
  if (now - lastConfig >= CONFIG_INTERVAL) {

    lastConfig = now;

    if (WiFi.status() == WL_CONNECTED) {

      bool updated = fetchConfiguration();

      if (updated) {
        configurationValid = true;
      }
    }
  }

  // Measurement
  if (now - lastMeasurement >= MEASURE_INTERVAL) {

    lastMeasurement = now;

    measureAll();

    protectionCheck();

    activateNextChannel();

    printStatus();
  }

  // Logging
  if (now - lastLog >= LOG_INTERVAL) {

    lastLog = now;

    pushLog();
  }

  // No automatic fault reset.
  delay(5);
}
