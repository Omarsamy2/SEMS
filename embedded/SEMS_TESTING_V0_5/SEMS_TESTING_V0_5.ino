
#include <Arduino.h>
#include <Wire.h>
#include <WiFi.h>
#include <WebServer.h>
#include <math.h>

// =====================================================
// SMART ENERGY MANAGEMENT SYSTEM
// SEMS Firmware v1.0
// Controller: ESP32-S3
// =====================================================

// ---------------- HARDWARE CONFIGURATION -------------

#define SDA_PIN       8
#define SCL_PIN       9
#define MOSFET_PIN    4
#define I2C_FREQ      100000
#define SERIAL_BAUD   115200

// ---------------- WIFI CONFIGURATION -----------------
// Leave SSID empty to operate without WiFi.

#if __has_include("secrets.h")
#include "secrets.h"
#else
const char* WIFI_SSID = "";
const char* WIFI_PASSWORD = "";
#endif

WebServer server(80);

bool wifiEnabled = false;
bool serverStarted = false;
unsigned long lastWifiAttempt = 0;

// ---------------- INA260 REGISTERS -------------------

#define REG_CURRENT       0x01
#define REG_VOLTAGE       0x02
#define REG_POWER         0x03
#define REG_MANUFACTURER  0xFE
#define REG_DIE_ID        0xFF

#define MANUFACTURER_ID   0x5449
#define DIE_ID            0x2270

// ---------------- ENERGY MANAGEMENT -----------------

float powerBudget = 0.70f;
float recoveryThreshold = 0.60f;

// Estimated incremental fan power, based on testing.
float estimatedFanPower = 0.29f;

// Example electricity rate in dollars per kWh.
float electricityRate = 0.15f;

const unsigned long SAMPLE_INTERVAL = 500;
const unsigned long REPORT_INTERVAL = 1000;
const unsigned long OVERLOAD_DURATION = 3000;
const unsigned long MINIMUM_OFF_TIME = 10000;
const unsigned long FAN_TEST_DURATION = 5000;
const unsigned long MAX_SAMPLE_GAP = 2000;

const int SENSOR_COUNT = 3;

// ---------------- SENSOR DATA ------------------------

struct Sensor {
    uint8_t address;
    const char* name;

    bool online;
    bool previousValid;

    float voltage;
    float current;
    float power;
    float previousPower;
    float peakPower;

    double energyWh;
    double measuredSeconds;
};

Sensor sensors[SENSOR_COUNT] = {
    {0x40, "Cooling Fan"},
    {0x41, "Secondary Load"},
    {0x44, "Resistive Load"}
};

// ---------------- SYSTEM STATE -----------------------

enum OperatingMode {
    MANUAL_MODE,
    AUTO_MODE
};

OperatingMode operatingMode = MANUAL_MODE;

bool i2cReady = false;
bool fanEnabled = false;
bool liveReadings = false;
bool jsonStream = false;
bool fanTestActive = false;
bool loadShed = false;
bool sensorFault = true;
bool overBudget = false;

int onlineSensors = 0;

float totalVoltage = 0;
float totalCurrent = 0;
float totalPower = 0;
float peakTotalPower = 0;
float previousTotalPower = 0;

bool previousTotalValid = false;
bool previousFanState = false;

double totalEnergyWh = 0;
double estimatedSavedWh = 0;
double totalMeasuredSeconds = 0;
double fanOperatingSeconds = 0;

unsigned long lastSample = 0;
unsigned long lastReport = 0;
unsigned long lastFanChange = 0;
unsigned long fanTestStart = 0;
unsigned long overloadStart = 0;
unsigned long lastRuntimeUpdate = 0;

uint32_t loadSheddingEvents = 0;

String commandBuffer = "";

// =====================================================
// INA260 REGISTER COMMUNICATION
// =====================================================

bool readRegister(uint8_t address,
                  uint8_t reg,
                  uint16_t &value) {

    if (!i2cReady) {
        return false;
    }

    Wire.beginTransmission(address);
    Wire.write(reg);

    if (Wire.endTransmission(false) != 0) {
        return false;
    }

    if (Wire.requestFrom(address, (uint8_t)2) != 2) {
        return false;
    }

    if (Wire.available() < 2) {
        return false;
    }

    uint8_t highByte = Wire.read();
    uint8_t lowByte = Wire.read();

    value = ((uint16_t)highByte << 8) | lowByte;

    return true;
}

// =====================================================
// VERIFY SENSOR IDENTITY
// =====================================================

bool verifySensor(uint8_t address) {

    uint16_t manufacturer = 0;
    uint16_t dieID = 0;

    if (!readRegister(address,
                      REG_MANUFACTURER,
                      manufacturer)) {
        return false;
    }

    if (!readRegister(address,
                      REG_DIE_ID,
                      dieID)) {
        return false;
    }

    return manufacturer == MANUFACTURER_ID &&
           (dieID & 0xFFF0) == DIE_ID;
}

// =====================================================
// READ SENSOR MEASUREMENTS
// =====================================================

bool readSensor(Sensor &sensor) {

    uint16_t rawCurrent;
    uint16_t rawVoltage;
    uint16_t rawPower;

    if (!verifySensor(sensor.address) ||
        !readRegister(sensor.address,
                      REG_CURRENT, rawCurrent) ||
        !readRegister(sensor.address,
                      REG_VOLTAGE, rawVoltage) ||
        !readRegister(sensor.address,
                      REG_POWER, rawPower)) {

        sensor.online = false;

        sensor.voltage = NAN;
        sensor.current = NAN;
        sensor.power = NAN;

        return false;
    }

    // Current: signed, 1.25 mA per bit.
    sensor.current = (int16_t)rawCurrent * 0.00125f;

    // Bus voltage: 1.25 mV per bit.
    sensor.voltage = rawVoltage * 0.00125f;

    // Power: 10 mW per bit.
    sensor.power = rawPower * 0.010f;

    sensor.online = true;

    if (sensor.power > sensor.peakPower) {
        sensor.peakPower = sensor.power;
    }

    return true;
}

// =====================================================
// TRACK FAN OPERATING TIME
// =====================================================

void updateRuntime() {

    unsigned long now = millis();

    double elapsedSeconds =
        (now - lastRuntimeUpdate) / 1000.0;

    lastRuntimeUpdate = now;

    if (fanEnabled) {
        fanOperatingSeconds += elapsedSeconds;
    }

    // Estimated avoided energy during load shedding.
    if (operatingMode == AUTO_MODE &&
        loadShed &&
        !fanEnabled &&
        !sensorFault) {

        estimatedSavedWh +=
            estimatedFanPower * elapsedSeconds / 3600.0;
    }
}

// =====================================================
// MOSFET CONTROL
// =====================================================

void setFan(bool enabled, const char* reason) {

    if (enabled && sensorFault) {

        Serial.println(
            "ERROR: Cannot enable fan. Sensor fault."
        );

        return;
    }

    if (fanEnabled == enabled) {
        return;
    }

    updateRuntime();

    digitalWrite(MOSFET_PIN, enabled ? HIGH : LOW);

    fanEnabled = enabled;
    lastFanChange = millis();

    Serial.printf(
        "\nFAN: %s | GPIO4: %s\n",
        enabled ? "ON" : "OFF",
        enabled ? "HIGH" : "LOW"
    );

    Serial.printf("Reason: %s\n", reason);
}

// =====================================================
// COLLECT ALL SENSOR DATA AND INTEGRATE ENERGY
// =====================================================

void sampleSensors() {

    unsigned long now = millis();
    unsigned long elapsedMs = now - lastSample;

    bool validInterval =
        lastSample != 0 &&
        elapsedMs <= MAX_SAMPLE_GAP;

    lastSample = now;

    double elapsedSeconds = elapsedMs / 1000.0;

    double elapsedHours = elapsedSeconds / 3600.0;

    totalVoltage = 0;
    totalCurrent = 0;
    totalPower = 0;
    onlineSensors = 0;

    for (int i = 0; i < SENSOR_COUNT; i++) {

        Sensor &s = sensors[i];

        bool valid = readSensor(s);

        if (valid) {

            onlineSensors++;

            totalVoltage += s.voltage;
            totalCurrent += s.current;
            totalPower += s.power;

            // Trapezoidal energy integration.
            if (validInterval && s.previousValid) {

                double averagePower =
                    (s.previousPower + s.power) / 2.0;

                s.energyWh += averagePower * elapsedHours;
                s.measuredSeconds += elapsedSeconds;
            }

            s.previousPower = s.power;
        }

        s.previousValid = valid;
    }

    if (onlineSensors > 0) {
        totalVoltage /= onlineSensors;
    }

    bool allOnline = onlineSensors == SENSOR_COUNT;

    if (allOnline) {

        if (validInterval && previousTotalValid) {

            double averagePower =
                (previousTotalPower + totalPower) / 2.0;

            totalEnergyWh += averagePower * elapsedHours;

            totalMeasuredSeconds += elapsedSeconds;
        }

        previousTotalPower = totalPower;

        if (totalPower > peakTotalPower) {
            peakTotalPower = totalPower;
        }
    }

    previousTotalValid = allOnline;

    // Fail-safe response to lost sensor communication.
    if (!allOnline) {

        if (!sensorFault) {
            Serial.println(
                "FAULT: Sensor communication lost."
            );
        }

        updateRuntime();

        sensorFault = true;
        fanTestActive = false;
        loadShed = false;
        overBudget = false;

        setFan(false, "Sensor failure");

        // Require manual reactivation after a fault.
        operatingMode = MANUAL_MODE;

    } else {

        if (sensorFault) {
            Serial.println("All sensors online.");
        }

        sensorFault = false;
    }

    previousFanState = fanEnabled;
}

// =====================================================
// AUTOMATIC ENERGY MANAGEMENT
// =====================================================

void managePower() {

    if (operatingMode != AUTO_MODE ||
        sensorFault ||
        fanTestActive) {

        overBudget = false;
        return;
    }

    unsigned long now = millis();

    // Monitor for sustained power-budget violations.
    if (fanEnabled && totalPower > powerBudget) {

        if (!overBudget) {

            overBudget = true;
            overloadStart = now;

            Serial.println(
                "WARNING: Power budget exceeded."
            );
        }

        if (now - overloadStart >= OVERLOAD_DURATION) {

            Serial.println("\nLOAD SHEDDING ACTIVATED");

            Serial.printf("Total power: %.3f W\n",
                          totalPower);

            Serial.printf("Power budget: %.3f W\n",
                          powerBudget);

            setFan(false, "Power budget exceeded");

            loadShed = true;
            loadSheddingEvents++;

            overBudget = false;
        }

    } else {

        overBudget = false;
    }

    // Recover only when sufficient headroom exists.
    if (loadShed && !fanEnabled) {

        bool minimumOffTimePassed =
            now - lastFanChange >= MINIMUM_OFF_TIME;

        bool belowRecoveryThreshold =
            totalPower <= recoveryThreshold;

        bool sufficientHeadroom =
            totalPower + estimatedFanPower
            <= powerBudget - 0.02f;

        if (minimumOffTimePassed &&
            belowRecoveryThreshold &&
            sufficientHeadroom) {

            updateRuntime();

            loadShed = false;

            setFan(true, "Sufficient power headroom");

            Serial.println("LOAD RECOVERY COMPLETE");
        }
    }
}

// =====================================================
// DISPLAY LIVE MEASUREMENTS
// =====================================================

void printReadings() {

    Serial.println("\n===== SEMS POWER READINGS =====");

    for (int i = 0; i < SENSOR_COUNT; i++) {

        Sensor &s = sensors[i];

        Serial.printf("\n%s [0x%02X]\n",
                      s.name, s.address);

        if (!s.online) {

            Serial.println("OFFLINE");
            continue;
        }

        Serial.printf("Voltage: %.3f V\n", s.voltage);
        Serial.printf("Current: %.4f A\n", s.current);
        Serial.printf("Power:   %.3f W\n", s.power);
        Serial.printf("Energy:  %.6f Wh\n", s.energyWh);
    }

    Serial.println("\n-------------------------------");

    Serial.printf("Sensors online: %d/%d\n",
                  onlineSensors, SENSOR_COUNT);

    if (onlineSensors == SENSOR_COUNT) {

        Serial.printf("Total current: %.4f A\n",
                      totalCurrent);

        Serial.printf("Total power: %.3f W\n",
                      totalPower);

    } else {

        Serial.println("Total power: INCOMPLETE");
    }

    Serial.printf("Total energy: %.6f Wh\n",
                  totalEnergyWh);

    Serial.printf("Power budget: %.3f W\n", powerBudget);

    Serial.printf("Fan state: %s\n",
                  fanEnabled ? "ON" : "OFF");

    Serial.printf("Mode: %s\n",
                  operatingMode == AUTO_MODE ?
                  "AUTO" : "MANUAL");

    Serial.printf("Load shedding: %s\n",
                  loadShed ? "ACTIVE" : "INACTIVE");

    Serial.println("===============================");
}

// =====================================================
// ENERGY STATISTICS
// =====================================================

void printEnergyStats() {

    Serial.println("\n===== SEMS ENERGY STATISTICS =====");

    for (int i = 0; i < SENSOR_COUNT; i++) {

        Sensor &s = sensors[i];

        double averagePower =
            s.measuredSeconds > 0 ?
            s.energyWh * 3600.0 / s.measuredSeconds :
            0;

        Serial.printf("\n%s [0x%02X]\n",
                      s.name, s.address);

        Serial.printf("Energy: %.6f Wh\n", s.energyWh);

        Serial.printf("Peak power: %.3f W\n", s.peakPower);

        Serial.printf("Average power: %.3f W\n",
                      averagePower);
    }

    double totalEnergyKWh = totalEnergyWh / 1000.0;

    double cost = totalEnergyKWh * electricityRate;

    double averageTotalPower =
        totalMeasuredSeconds > 0 ?
        totalEnergyWh * 3600.0 / totalMeasuredSeconds :
        0;

    Serial.println("\n------------ SYSTEM ------------");

    Serial.printf("Total energy: %.6f Wh\n",
                  totalEnergyWh);

    Serial.printf("Total energy: %.9f kWh\n",
                  totalEnergyKWh);

    Serial.printf("Peak power: %.3f W\n", peakTotalPower);

    Serial.printf("Average power: %.3f W\n",
                  averageTotalPower);

    Serial.printf("Fan ON time: %.1f seconds\n",
                  fanOperatingSeconds);

    Serial.printf("Estimated energy saved: %.6f Wh\n",
                  estimatedSavedWh);

    Serial.printf("Load shedding events: %lu\n",
                  (unsigned long)loadSheddingEvents);

    Serial.printf("Estimated electricity cost: $%.9f\n",
                  cost);

    Serial.println("==================================");
}

// =====================================================
// RESET ENERGY STATISTICS
// =====================================================

void resetEnergy() {

    updateRuntime();

    totalEnergyWh = 0;
    estimatedSavedWh = 0;
    totalMeasuredSeconds = 0;
    peakTotalPower = 0;
    fanOperatingSeconds = 0;
    loadSheddingEvents = 0;

    previousTotalValid = false;

    for (int i = 0; i < SENSOR_COUNT; i++) {

        sensors[i].energyWh = 0;
        sensors[i].measuredSeconds = 0;
        sensors[i].peakPower = 0;
        sensors[i].previousValid = false;
    }

    Serial.println("Energy statistics reset.");
}

// =====================================================
// JSON TELEMETRY FOR DASHBOARD
// =====================================================

String buildJSON() {

    String json;
    json.reserve(1800);

    json = "{";

    json += "\"firmware\":\"1.0\",";
    json += "\"uptime_ms\":";
    json += String(millis());
    json += ",";

    json += "\"mode\":\"";
    json += operatingMode == AUTO_MODE ?
            "AUTO" : "MANUAL";
    json += "\",";

    json += "\"fan_on\":";
    json += fanEnabled ? "true" : "false";
    json += ",";

    json += "\"load_shed\":";
    json += loadShed ? "true" : "false";
    json += ",";

    json += "\"sensor_fault\":";
    json += sensorFault ? "true" : "false";
    json += ",";

    json += "\"sensors_online\":";
    json += String(onlineSensors);
    json += ",";

    json += "\"total_power_w\":";

    if (sensorFault) {
        json += "null";
    } else {
        json += String(totalPower, 3);
    }

    json += ",\"total_current_a\":";

    if (sensorFault) {
        json += "null";
    } else {
        json += String(totalCurrent, 4);
    }

    json += ",\"total_energy_wh\":";
    json += String(totalEnergyWh, 6);

    json += ",\"peak_power_w\":";
    json += String(peakTotalPower, 3);

    json += ",\"power_budget_w\":";
    json += String(powerBudget, 3);

    json += ",\"energy_saved_wh\":";
    json += String(estimatedSavedWh, 6);

    json += ",\"fan_runtime_s\":";
    json += String(fanOperatingSeconds, 1);

    json += ",\"load_shedding_events\":";
    json += String(loadSheddingEvents);

    json += ",\"estimated_cost_usd\":";
    json += String(
        totalEnergyWh / 1000.0 * electricityRate, 9
    );

    json += ",\"sensors\":[";

    for (int i = 0; i < SENSOR_COUNT; i++) {

        Sensor &s = sensors[i];

        if (i > 0) {
            json += ",";
        }

        json += "{";

        json += "\"name\":\"";
        json += s.name;
        json += "\",";

        json += "\"address\":\"0x";
        json += String(s.address, HEX);
        json += "\",";

        json += "\"online\":";
        json += s.online ? "true" : "false";

        json += ",\"voltage_v\":";
        json += s.online ? String(s.voltage, 3)
                         : String("null");

        json += ",\"current_a\":";
        json += s.online ? String(s.current, 4)
                         : String("null");

        json += ",\"power_w\":";
        json += s.online ? String(s.power, 3)
                         : String("null");

        json += ",\"energy_wh\":";
        json += String(s.energyWh, 6);

        json += ",\"peak_power_w\":";
        json += String(s.peakPower, 3);

        json += "}";
    }

    json += "]}";

    return json;
}

// =====================================================
// WIFI AND HTTP TELEMETRY
// =====================================================

void setupWiFi() {

    if (strlen(WIFI_SSID) == 0) {

        Serial.println("WiFi disabled.");
        Serial.println("Serial operation available.");

        return;
    }

    wifiEnabled = true;

    WiFi.mode(WIFI_STA);
    WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

    lastWifiAttempt = millis();

    server.on("/", HTTP_GET, []() {

        server.send(
            200,
            "text/plain",
            "SEMS v1.0 - GET /api/telemetry"
        );
    });

    server.on("/api/telemetry", HTTP_GET, []() {

        server.sendHeader("Cache-Control", "no-store");

        server.send(
            200,
            "application/json",
            buildJSON()
        );
    });

    Serial.println("Connecting to WiFi...");
}

void manageWiFi() {

    if (!wifiEnabled) {
        return;
    }

    if (WiFi.status() == WL_CONNECTED) {

        if (!serverStarted) {

            server.begin();
            serverStarted = true;

            Serial.println("\nWiFi connected!");

            Serial.print("IP address: ");
            Serial.println(WiFi.localIP());

            Serial.print("Telemetry URL: http://");
            Serial.print(WiFi.localIP());
            Serial.println("/api/telemetry");
        }

        server.handleClient();

    } else {

        if (serverStarted) {
            server.stop();
            serverStarted = false;
        }

        if (millis() - lastWifiAttempt >= 15000) {

            lastWifiAttempt = millis();

            WiFi.reconnect();

            Serial.println("Reconnecting WiFi...");
        }
    }
}

// =====================================================
// SCAN EXPECTED INA260 SENSORS
// =====================================================

void scanSensors() {

    Serial.println("\n===== INA260 SENSOR SCAN =====");

    int count = 0;

    for (int i = 0; i < SENSOR_COUNT; i++) {

        bool verified = verifySensor(sensors[i].address);

        Serial.printf(
            "0x%02X | %s | %s\n",
            sensors[i].address,
            sensors[i].name,
            verified ? "VERIFIED" : "NOT FOUND"
        );

        if (verified) {
            count++;
        }
    }

    Serial.printf("Verified sensors: %d/%d\n",
                  count, SENSOR_COUNT);

    Serial.println("=============================");

    sampleSensors();
}

// =====================================================
// FIVE-SECOND FAN TEST
// =====================================================

void startFanTest() {

    sampleSensors();

    if (sensorFault) {

        Serial.println("Fan test aborted: sensor fault.");
        return;
    }

    updateRuntime();

    operatingMode = MANUAL_MODE;
    loadShed = false;
    overBudget = false;

    setFan(false, "Fan test preparation");

    setFan(true, "Five-second fan test");

    fanTestActive = true;
    fanTestStart = millis();

    Serial.println("Fan enabled for 5 seconds.");
}

// =====================================================
// HELP MENU
// =====================================================

void printHelp() {

    Serial.println("\n===== SEMS v1.0 COMMANDS =====");

    Serial.println("HELP          - Display commands");
    Serial.println("PING          - Controller test");
    Serial.println("SCAN          - Verify sensors");
    Serial.println("READ          - Current measurements");
    Serial.println("STATUS        - System status");
    Serial.println("START         - Live measurements");
    Serial.println("STOP          - Stop fan and streaming");

    Serial.println("FAN ON        - Manual fan ON");
    Serial.println("FAN OFF       - Manual fan OFF");
    Serial.println("FAN TEST      - Five-second test");
    Serial.println("FAN STATUS    - Fan control status");

    Serial.println("AUTO          - Automatic load management");
    Serial.println("MANUAL        - Manual mode, fan OFF");
    Serial.println("BUDGET 0.70   - Set power budget (W)");

    Serial.println("ENERGY        - Energy statistics");
    Serial.println("RESET ENERGY  - Reset statistics");
    Serial.println("RATE 0.15     - Electricity $/kWh");

    Serial.println("JSON          - Single JSON report");
    Serial.println("JSON START    - Continuous JSON reports");
    Serial.println("JSON STOP     - Stop JSON reports");
    Serial.println("WIFI          - WiFi connection status");

    Serial.println("==============================");
}

// =====================================================
// SERIAL COMMAND PROCESSING
// =====================================================

void processCommand(String command) {

    command.trim();
    command.toUpperCase();

    if (command == "HELP") {

        printHelp();

    } else if (command == "PING") {

        Serial.println("PONG - SEMS ONLINE");

    } else if (command == "SCAN") {

        scanSensors();

    } else if (command == "READ" ||
               command == "STATUS") {

        sampleSensors();
        printReadings();

    } else if (command == "START") {

        liveReadings = true;

        Serial.println("Live measurements enabled.");

    } else if (command == "STOP" ||
               command == "FAN OFF" ||
               command == "MANUAL") {

        updateRuntime();

        operatingMode = MANUAL_MODE;
        fanTestActive = false;
        loadShed = false;
        overBudget = false;

        setFan(false, "Manual stop");

        if (command == "STOP") {

            liveReadings = false;
            jsonStream = false;
        }

        Serial.println("Manual mode. Fan OFF.");

    } else if (command == "FAN ON") {

        sampleSensors();
        updateRuntime();

        operatingMode = MANUAL_MODE;
        fanTestActive = false;
        loadShed = false;
        overBudget = false;

        setFan(true, "Manual command");

    } else if (command == "FAN STATUS") {

        Serial.printf("Fan command: %s\n",
                      fanEnabled ? "ON" : "OFF");

    } else if (command == "FAN TEST") {

        startFanTest();

    } else if (command == "AUTO") {

        sampleSensors();

        if (sensorFault) {

            Serial.println(
                "AUTO unavailable: sensor fault."
            );

            return;
        }

        updateRuntime();

        operatingMode = AUTO_MODE;
        fanTestActive = false;
        overBudget = false;
        loadShed = false;

        Serial.println("AUTOMATIC MODE ENABLED");

        // Start the demonstration with the fan ON.
        setFan(true, "Automatic mode started");

    } else if (command.startsWith("BUDGET ")) {

        float value = command.substring(7).toFloat();

        if (isfinite(value) &&
            value >= 0.10f && value <= 10.0f) {

            powerBudget = value;

            recoveryThreshold = powerBudget - 0.10f;

            overBudget = false;

            Serial.printf(
                "Power budget set to %.3f W\n",
                powerBudget
            );

        } else {

            Serial.println("Invalid power budget.");
        }

    } else if (command == "ENERGY") {

        updateRuntime();
        printEnergyStats();

    } else if (command == "RESET ENERGY") {

        resetEnergy();

    } else if (command.startsWith("RATE ")) {

        float value = command.substring(5).toFloat();

        if (isfinite(value) && value > 0 && value <= 10) {

            electricityRate = value;

            Serial.printf(
                "Electricity rate: $%.3f/kWh\n",
                electricityRate
            );

        } else {

            Serial.println("Invalid electricity rate.");
        }

    } else if (command == "JSON") {

        Serial.println(buildJSON());

    } else if (command == "JSON START") {

        jsonStream = true;

        Serial.println("JSON telemetry enabled.");

    } else if (command == "JSON STOP") {

        jsonStream = false;

        Serial.println("JSON telemetry disabled.");

    } else if (command == "WIFI") {

        if (WiFi.status() == WL_CONNECTED) {

            Serial.print("IP address: ");
            Serial.println(WiFi.localIP());

        } else {

            Serial.println("WiFi not connected.");
        }

    } else {

        Serial.println("Unknown command. Type HELP.");
    }
}

// =====================================================
// SETUP
// =====================================================

void setup() {

    pinMode(MOSFET_PIN, OUTPUT);
    digitalWrite(MOSFET_PIN, LOW);

    Serial.begin(SERIAL_BAUD);

    delay(1500);

    Serial.println("\n================================");
    Serial.println(" SMART ENERGY MANAGEMENT SYSTEM");
    Serial.println("================================");
    Serial.println("Firmware Version: 1.0");
    Serial.println("Controller: ESP32-S3");
    Serial.println("Operating Mode: MANUAL");
    Serial.println("================================");

    i2cReady = Wire.begin(SDA_PIN, SCL_PIN, I2C_FREQ);
    Wire.setTimeOut(50);

    Serial.println(
        i2cReady ? "I2C initialized."
                 : "I2C initialization failed."
    );

    lastRuntimeUpdate = millis();
    lastFanChange = millis();

    scanSensors();
    setupWiFi();

    printHelp();

    Serial.println("\nSEMS SYSTEM READY");
}

// =====================================================
// MAIN LOOP
// =====================================================

void loop() {

    updateRuntime();

    // Receive serial commands.
    while (Serial.available() > 0) {

        char c = Serial.read();

        if (c == '\n' || c == '\r') {

            if (commandBuffer.length() > 0) {

                processCommand(commandBuffer);
                commandBuffer = "";
            }

        } else if (commandBuffer.length() < 80) {

            commandBuffer += c;
        }
    }

    unsigned long now = millis();

    // Finish automatic five-second fan test.
    if (fanTestActive &&
        now - fanTestStart >= FAN_TEST_DURATION) {

        fanTestActive = false;

        setFan(false, "Fan test completed");

        Serial.println("FAN TEST COMPLETE");
    }

    // Collect measurements and enforce power budget.
    if (millis() - lastSample >= SAMPLE_INTERVAL) {

        sampleSensors();
        managePower();
    }

    // Print human-readable or JSON telemetry.
    if (millis() - lastReport >= REPORT_INTERVAL) {

        lastReport = millis();

        if (liveReadings || fanTestActive) {
            printReadings();
        }

        if (jsonStream) {
            Serial.println(buildJSON());
        }
    }

    manageWiFi();

    delay(5);
}
