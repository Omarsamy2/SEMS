# SEMS Dashboard v0.5 — Three-channel DC prototype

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
- Both require a local (ignored) secrets.h next to the sketch for Wi-Fi:
```cpp
const char* WIFI_SSID = "your-network";
const char* WIFI_PASSWORD = "your-new-password";
```
No credentials should be committed. Rotate any previously exposed password.

New sketch: GPIO8 SDA, GPIO9 SCL; INA260 0x40,0x41,0x44; proposed MOSFET GPIO4,5,6 respectively. Verify GPIO availability, sensor/load mapping, DC supply, logic-level FET ratings, external gate pulldowns, inductive-load flyback protection and independent fusing before powering. All outputs start OFF. Do not use this breadboard prototype with mains AC.

In Arduino IDE select ESP32S3 Dev Module, upload and open Serial Monitor (115200, newline). Use SCAN and READ. Enter printed http://<private-IP>/api/telemetry under Dashboard Settings > ESP32 Wi-Fi and Save. Both laptop and ESP32 must be on the same reachable network. The backend proxies GET telemetry (private IPv4, port 80). Old WebSocket mode still accepts legacy telemetry.

## Three-load serial commands
- LOAD 1 ON / LOAD 1 OFF (repeat with IDs 2,3)
- PRIORITY 1 1 (1 highest, 3 lowest)
- LOCK 1 ON / LOCK 1 OFF (only protects against ordinary budget shedding)
- CURRENT 1 0.20 (individual software threshold; provisional firmware maximum 0.25 A)
- EXPECT 1 0.30 (measured incremental startup-aware watts required for restoration)
- BUDGET 0.70 (0.1–10 W)
- AUTO / MANUAL / STOP / CLEAR 1 / READ
AUTO manages only requested loads. Sustained over-budget for 3 s sheds one unlocked lowest-priority load; further shedding requires another sustained interval. Restoration requires at least 10 s off and sufficient configured headroom. Sensor loss stops all loads; overcurrent trips individual channels regardless of lock; CLEAR n does not turn a load on. STOP always shuts all loads off. No thermal sensor or hardware-certified protection is implemented.

## Limitations
Dashboard hardware controls are read-only; serial commands remain authoritative. No unauthenticated network switching. Firmware settings reset on reboot. Software current and power limits do not replace fuses or a properly rated current-limited supply. Firmware and UI require build/bench testing. Energy totals are estimates from observed samples; missing sensor readings are excluded. This is a DC prototype, not an AC installation or certified protective device.
