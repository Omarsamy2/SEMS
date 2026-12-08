# SEMS Dashboard v0.6 — Three-channel DC prototype

## Run
Requires Node.js 22.13+ (24 LTS recommended).
```sh
npm install
npm run server
```
Second terminal: `npm run dev`. Open http://127.0.0.1:5173.

SQLite at data/sems.db retains settings, per-channel readings, events and estimated energy. Back up the database before upgrading. Simulation and hardware settings/energy are separate.

## Firmware
- Original single-MOSFET firmware: embedded/SEMS_TESTING_V0_5/SEMS_TESTING_V0_5.ino.
- New three-load firmware: embedded/SEMS_3_LOAD_V0_5/SEMS_3_LOAD_V0_5.ino.
- Both support a local (ignored) secrets.h next to the sketch for Wi-Fi:
```cpp
const char* WIFI_SSID = "your-network";
const char* WIFI_PASSWORD = "your-new-password";
```
No credentials should be committed. Rotate any previously exposed password.

New sketch: GPIO8 SDA, GPIO9 SCL; INA260 0x40,0x41,0x44; confirmed MOSFET GPIO4,5,6 respectively. Verify GPIO availability, sensor/load mapping, DC supply, logic-level FET ratings, external gate pulldowns, inductive-load flyback protection and independent fusing before powering. All outputs start OFF. Do not use this breadboard prototype with mains AC.

In Arduino IDE select ESP32S3 Dev Module, upload and open Serial Monitor (115200, newline). Use SCAN and READ. Enter printed http://<private-IP>/api/telemetry under Dashboard Settings > ESP32 Wi-Fi and Save. Both laptop and ESP32 must be on the same reachable network. The backend proxies GET telemetry (private IPv4, port 80). Old WebSocket mode still accepts legacy telemetry.

## Three-load serial commands
- LOAD 1 ON / LOAD 1 OFF (repeat with IDs 2,3)
- PRIORITY 1 1 (1 highest, 3 lowest)
- LOCK 1 ON / LOCK 1 OFF (only protects against ordinary budget shedding)
- CURRENT 1 0.20 (individual software threshold; configured maximum 5 A; separate bench ceiling 0.25 A)
- EXPECT 1 0.30 (measured incremental startup-aware watts required for restoration)
- BUDGET 0.70 (0.1–10 W)
- AUTO / MANUAL / STOP / CLEAR 1 / READ
AUTO manages only requested loads. Sustained over-budget for 3 s sheds one unlocked lowest-priority load; further shedding requires another sustained interval. Restoration requires at least 10 s off and sufficient configured headroom. Sensor loss stops all loads; overcurrent trips individual channels regardless of lock; CLEAR n does not turn a load on. STOP always shuts all loads off. No thermal sensor or hardware-certified protection is implemented.

## Limitations
Hardware controls are disabled unless the ESP32 and local backend have a matching control token. Serial remains authoritative if the dashboard disconnects. Firmware settings reset on reboot. Software current and power limits do not replace fuses or a properly rated current-limited supply. Firmware and UI require build/bench testing. Energy totals are estimates from observed samples; missing sensor readings are excluded. This is a DC prototype, not an AC installation or certified protective device.

## v0.6 live control and demonstration
The three-load sketch supports independent switching on GPIO4/5/6, per-channel fault and priority states, estimated restore power (configured or learned with 20% margin), 500 ms sensing and optional 1 s JSON streaming (`START`, `PAUSE`), `TEST n` (5 seconds in manual mode), and `PING`. `STOP` stops streaming and all outputs. Low-current advisory requires 3 s below 5 mA with a meaningful expected load; it is not definitive proof of disconnection. Energy is integrated in Wh and converted to kWh/cost; SQLite retains dashboard estimates separately.

For optional Wi-Fi commands, add to the three-load sketch's ignored secrets.h:
```cpp
#define SEMS_CONTROL_TOKEN "replace-with-a-random-token-at-least-24-characters"
#define SEMS_AP_PASSWORD "replace-with-a-private-hotspot-password"
```
Generate a token locally (e.g. `openssl rand -hex 24`), and launch the local API with the identical value: `SEMS_CONTROL_TOKEN='your-token' npm run server`. Do not commit or share credentials. With blank WIFI_SSID and an AP password, join SEMS-Prototype and use the printed private IP. Otherwise use station Wi-Fi. HTTP is unencrypted: use a trusted isolated demo network only; do not expose the API or ESP32 to the internet. The dashboard offers explicit ON/OFF, AUTO/MANUAL/STOP, fault clear and separate Apply settings. A command acknowledgment means the GPIO was commanded, not proof that current flows. All loads remain off at startup. Settings are volatile on firmware; saved dashboard values are not automatically applied or rearmed.

Bench limits: 0.25 A/channel for the present hardware; 5 A is the configurable design maximum in v0.8, but actual prototype trips remain limited to 0.25 A. No thermal sensor is installed; no temperature-based trip is claimed. Verify MOSFET enhancement at 3.3 V or use an appropriate gate driver; use external pulldowns, fuses/current-limited 5 V supply and flyback diodes where needed. Test one load at a time before automatic mode. Do not use mains.

## v0.7 diagnostics and limits
Channels 2 and 3 are LEDs in the current prototype. The firmware records the first latched fault and its readings when available; the dashboard displays the reason and trip values. Low-current/disconnection and voltage range warnings are advisory, not trips. Current while commanded OFF warrants a wiring check. CLEAR requires online sensors and near-zero current (at most 5 mA); it never energizes a load. Never bypass a real overcurrent fault. LEDs need individual series resistors sized for supply voltage and LED rating (e.g. 330 ohms for a typical indicator LED on this 5 V bench supply); disconnect power before inspecting wiring.
New serial commands: POWER n W (0 disables; 0–2 W software trip), VMIN n V / VMAX n V (0 disables; 0–6 V bus-voltage warnings only). Existing 0.25 A hard software ceiling unchanged. Current can be set 0.01–5 A in v0.8; the effective prototype software threshold remains the lower of the configured value and 0.25 A. The MOSFETs switch the existing supply; the INA260 measures bus voltage, not adjustable output voltage. No voltage regulation or PWM is implemented. Actual voltage regulation requires suitable hardware. Use the dashboard settings Apply button to send limits; Read current ESP32 settings copies the controller settings into the form. Save persists dashboard metadata only. Firmware update and backend restart required for new commands. Existing SQLite settings may retain old channel names; rename them in Settings if desired.

## v0.8 current-limit dropdown
Settings provides a dropdown per channel, with choices from 0.01 A to 5 A. Fresh configurations and firmware boot default to a 5 A configured design maximum. Existing saved values remain unchanged; select 5 A and Save, then Apply to ESP32. The firmware independently enforces a provisional 0.25 A prototype ceiling, reports both values and the effective trip limit, and labels bench overcurrent separately. Do not use this breadboard to carry 5 A. A properly rated and independently fused hardware assembly, gate drive, wiring and supply must be verified before increasing the prototype ceiling. Software is not primary overcurrent protection.
