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

## v0.9 passive automatic load profiling
A supplier lists AML-7361 as a 5 V, 60 mA, 0.30 W incandescent bi-pin lamp, not a conventional LED: https://www.elexp.com/collections/new-collection/products/t-1-3-4-incandescent-bi-pin-lamp-5v-0-06a. Verify the exact part and circuit. Earlier approximately 2 A trip readings must be investigated before any powered test. Use independent current limiting/fusing and a properly rated supply; the firmware does not make an unknown load safe to energize.

After a deliberate ON request, the firmware waits 2 s and samples six readings at least 500 ms apart. Only stable positive-current readings within 4–5.5 V and existing protection limits are learned. An AML-like electrical signature (4.5–5.5 V, 40–85 mA, 0.18–0.47 W) is a tentative match, never a model identification. Other stable readings become generic DC. Expected restore watts are updated to measured watts plus 20% headroom (at least 0.30 W for an AML-like match); observed peak power continues to be considered by the existing restoration logic. Automatic profiling never changes current/power/voltage safety thresholds, priority, lock, or relay state. A new explicit ON request invalidates stale learned data; faults invalidate profiles. OFF state cannot detect a passive connected device. Learned values are volatile, not persistent across reboot. The dashboard displays live/last-known measurements and logs new profile classifications. Automatic-profile channels without a valid profile will not auto-restore; learn them in MANUAL controller mode before enabling AUTO shedding. Manual mode for profiling is independent of system MANUAL/AUTO shedding. `PROFILE n AUTO` enables learning; `PROFILE n MANUAL` freezes the existing expected estimate; `EXPECT n W` selects manual expected watts. Existing saved settings with nonzero rated watts default to manual unless auto is explicitly selected. Use Settings > Save then Apply. Firmware v0.9 required.

## v0.10 — Manual restart after power interruption
All outputs default OFF on reset. With the controller still powered, any sampled bus outside 4.0–5.5 V, unavailable sensor, or sampling gap above 1 s cancels all ON requests (including shed/locked loads), disables AUTO, and requires a new explicit LOAD n ON after all three buses are in range for at least 1 s. Supply recovery alone does not energize anything. Normal budget shedding/restoration still works for requested loads while supply stays qualified. A manual restart flag is cleared only by an accepted LOAD n ON; a deliberate serial TEST remains temporary and is not a restore request. Existing fault latches and current ceiling remain unchanged. Dashboard displays supply readiness and disables ON when the interlock is open. Reconnecting does not replay ON requests. This is a 5 V prototype software interlock, not a certified safety circuit: all INA260 VBUS inputs must sense the unswitched load supply even with every MOSFET OFF, external gate pulldowns are required, and dips between samples or during blocked execution may be missed. For guaranteed anti-restart after short interruptions, add an independent undervoltage/power-good hardware latch that gates the MOSFETs and requires manual reset. Test first with loads OFF; all three bus readings must be in range before trying ON. If OFF readings are zero despite verified 5 V input, fix the sensing topology rather than bypassing the interlock. Firmware and dashboard v0.10 require physical verification.

## Dashboard v0.10.1 — automatic power graph scaling
Overview and History now use a zero-based, adaptive watts axis for the last 80 session samples, with 15% headroom rounded to a readable range and a 0.05 W hardware minimum display range. Decimal tick labels reveal sub-watt changes. The power budget is always listed numerically and drawn as a dashed line only when within the measured display range; it never forces the axis to zoom out. Missing sensor samples and long gaps break plotted lines, and stale readings are identified. Simulation keeps its own 1 W minimum display range. These changes are display-only and require no firmware upload or electrical setting changes.

## v0.11 — Priority and budget controls
Apply power budget only sends BUDGET, never saved channel protection settings. Apply all channel settings is available in MANUAL mode only, excludes BUDGET, and can still partially apply if communication fails. Priorities are 1 highest through 3 lowest; channel number breaks ties. AUTO sheds the lowest-priority unlocked active channel after sustained overload, then considers highest eligible pending load first. Lower-priority eligible requests wait rather than leapfrogging; if sufficient unlocked lower-priority capacity can be released for a higher-priority pending load, one lower-ranked channel is shed and measured again before restoration. Existing minimum OFF interval, headroom, safety faults, and power recovery interlock remain in force. Faulted/unqualified/unprofiled loads are not eligible for automatic restoration. Locks protect against budget shedding only. MANUAL cancels pending restoration requests, without turning off running loads. Test with measured total, not assumed 1 W: at ~0.83 W total, a 0.70 W budget should shed channel 3 with default priorities. No safety limit is increased automatically. Update firmware and restart backend/dashboard.

## v0.12 — Budget enforcement and measured load profiles
Apply budget & enable AUTO sends BUDGETAUTO (0.1–10 W), an explicit atomic command that sets the budget and enables automatic management only if supply is qualified. It does not request any load ON or clear a fault. Apply power budget only preserves mode. Repeating the same budget does not restart the overload timer. The dashboard reports actual mode, budget, measured power, next shed channel, countdown and no-unlocked-load conditions; it discards in-flight polling results across commands. Automatic matching learns voltage/current/power only, no part number classification, and sets expected watts to 120% of learned watts. Old event labels are translated for display without altering stored history. A detected outage still cancels requests; loads must be manually restarted. If telemetry says SHED but a physical lamp remains on, disconnect power and check the MOSFET/load wiring. Test with actual measured total above budget, unlocked loads, and qualified supply. Firmware and backend update required for BUDGETAUTO.

## v0.13 — Demo controls and unique priority ranks
PRIORITY n rank atomically swaps the selected channel with the current owner of that rank. PRIORITIES a b c sets all three channel ranks in one command and rejects duplicates. The dashboard draft swaps ranks immediately, normalizes legacy duplicate saved configurations by channel order, and sends the full permutation on Apply all channel settings in MANUAL mode. Live priority edits update the Settings draft; Save configuration remains explicit. Overview includes live budget, AUTO, MANUAL, STOP ALL and priority order. No new automatic activation or safety threshold changes. Firmware v0.13 and backend restart required. Verify hardware before recording.

## Dashboard v0.13.1 — Save priority synchronization
Save configuration persists settings and sends only the atomic PRIORITIES command if the connected v0.13 controller has a different live priority order. Loads and Overview display confirmed telemetry. Offline saves or changed telemetry endpoints remain local and show a clear message; reconnect and save again. No automatic replay on connection and no current, power, lock, budget or ON commands as part of priority synchronization. Firmware remains v0.13.
