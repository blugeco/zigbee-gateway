<!-- SPDX-License-Identifier: AGPL-3.0-only -->
<!-- Copyright (C) 2026 Alex.K. -->

# Zigbee Gateway (ESP32-C6)

`zigbee-gateway_v5` is an embedded gateway project for ESP32-C6 based on ESP-IDF 5.5.x.
Focus: stable layered architecture, business-logic isolation from HAL, host-side testability, and strict CI quality gates.

For a first installation, follow the [ESP32-C6 two-sensor setup guide](docs/setup/Two_Sensor_Setup.md) to check your hardware, flash the gateway, and verify temperature and humidity readings.

## Two-Sensor Deployment

- Use an ESP32-C6 with **16 MB of flash**. The existing Wi-Fi, Zigbee, and OTA partitions keep their offsets. The upper **8 MiB** is dedicated to telemetry. To migrate an existing board, set **Flash size** to **16 MB** and flash over USB to update the partition table. A full erase is unnecessary. [Partition table](partitions.csv)
- The gateway samples the latest temperature and humidity for each identified sensor **every five minutes** and logs the values locally, including during a Wi-Fi outage. The log accepts up to **6 MiB** across active and exported data. Two sensors at 64 bytes per sample would fill that in about **170 days**. At capacity, new samples are skipped until the collector frees space.
- The collector downloads a CSV batch from `GET /api/telemetry/export`, saves it durably, and sends `POST /api/telemetry/ack` with the returned `X-Telemetry-Batch` ID. An interrupted download keeps the batch available for retry, and new samples continue in the active log. Set a unique token under **Zigbee Gateway → Telemetry log** in `idf.py menuconfig` to enable both endpoints. An optional local NTP server supplies calendar timestamps. Boot ID and uptime are always present. [Setup diagram and API examples](docs/setup/Two_Sensor_Setup.md#local-telemetry-and-raspberry-pi-collection)
- The gateway starts its own **`bluenote`** hotspot at power-on. Its initial password is **`bluenote`**. Wi-Fi turns off after ten minutes with zero connected devices. Hold **BOOT** for two seconds to reopen it. Zigbee and telemetry logging continue with Wi-Fi off. [Hotspot and password setup](docs/setup/Using_The_Gateway.md#standalone-hotspot)
- The planned Raspberry Pi collector joins `bluenote` over a dedicated Wi-Fi interface. It can serve any dashboard from its home-network interface. Block forwarding between those interfaces because the gateway serves its controls and export API over HTTP. [Production hardening plan](docs/implementation/PRODUCTION_HARDENING_PLAN.md)
- In home Wi-Fi client mode, **Disable Home Assistant / MQTT** in the **Network** card stops the MQTT client and saves the preference across reboots. **Enable Home Assistant / MQTT** reconnects to the configured broker. [Gateway controls](docs/setup/Using_The_Gateway.md#1-connect-to-home-wi-fi-in-client-mode)

## Author

- `Alex.K.`

## What The Project Does

- starts a Zigbee gateway on ESP32-C6;
- provides a Web UI and HTTP API for control;
- uses separated layers `core -> service -> app_hal`;
- includes an active MQTT bridge transport/command/discovery path (Phase 2 completed);
- includes a Matter bridge runtime path (Phase 3 bridge/runtime contract completed; target-side Matter stack integration pending);
- includes production-grade gateway firmware OTA with signed manifests, staged packaging, and HIL validation;
- reports temperature (`0x0402`) **and** relative humidity (`0x0405`) telemetry end to end
  (HAL -> Service -> Core -> HTTP API -> MQTT -> Home Assistant);
- keeps `RCP update` as a separate follow-up track, not mixed into gateway OTA.

## Current Scope And Roadmap

| Phase | Repository Status | Main Protocols |
|------|-------------------|----------------|
| Phase 1 | Completed | Zigbee, HTTP, mDNS |
| Phase 2 | Completed: MQTT transport, topics, commands, status path, Home Assistant discovery, and broker HIL smoke | MQTT |
| Phase 3 | Completed for bridge/runtime contract, snapshot semantics, command/update loop, robustness gates, and host/HAL-shim checks; target-side Matter stack integration remains pending | Matter bridge runtime (future Matter-over-Thread/Wi-Fi integration) |
| Phase 4 | Completed for gateway OTA: signed manifest flow, staging bundle packaging, promotion tooling, direct-URL and staged HIL sign-off | HTTPS OTA |

## Current Status

- Gateway firmware OTA is implemented and validated on real hardware.
- Signed OTA manifests, trust anchors, key rotation scaffolding, packaging, and `staging -> production` promotion flow are in place.
- OTA HIL coverage now includes:
  - direct HTTPS firmware URL smoke
  - signed staging manifest success path
  - tampered-signature rejection path
- `RCP update` is not part of the completed gateway OTA baseline and remains a separate implementation track documented in [RCP.md](docs/implementation/RCP.md).

## Recent Changes: Relative Humidity Support (0x0405)

Humidity support was added as a full vertical slice mirroring the temperature path, so a
SONOFF SNZB-02P (or any device reporting cluster `0x0405`) now reports humidity through
the whole stack.

- **Core** - new `CoreTelemetryKind::kHumidityCentiPercent`; `CoreDeviceRecord` carries
  `humidity_centi_percent` + `has_humidity`; humidity is set/cleared independently of
  temperature and clamped defensively to `0..10000`.
- **Service** - `0x0405`/`0x0000` reports are decoded as hundredths of a percent;
  `0xFFFF` and values `>10000` are rejected as *invalid* (unavailable), not clamped.
  New reporting class `kHumidity` with default policy `5 s / 300 s / change 100`
  (1.00 %RH), `capability_flags 0x08`.
- **HTTP** - `GET /api/devices` adds `humidity_percent` (`number`, two decimals, or `null`).
- **Web UI** - the device telemetry cell shows `H: xx.xx %` next to `T: xx.xx °C`.
- **MQTT** - the telemetry payload adds `humidity_percent`; humidity-only changes publish a
  telemetry delta; Home Assistant Discovery publishes a humidity sensor entity
  (`device_class: humidity`, unit `%`, `state_class: measurement`).
- **Tests** - host unit tests (reducer, reporting semantics/profiles, serializer,
  discovery, device sync), host integration (`/api/devices`), and the target
  reporting-flow test cover humidity, including missing and invalid readings.
- **Docs** - full design record and the outstanding hardware test list in
  [Humidity_Support.md](docs/implementation/Humidity_Support.md).
- **HIL** - `scripts/run_gateway_snzb02p_humidity_hil_smoke.sh` drives the whole
  slice against a real gateway + SNZB-02P (join, identity, first 0x0402 + 0x0405
  report, range/format, optional reporting re-apply, MQTT telemetry, HA Discovery,
  humidity-change check, remove).

Notes:

- Temperature, battery, occupancy, and contact behaviour is unchanged; devices that
  report only temperature (or only humidity) keep working.
- The persisted Core state blob is versioned and length-checked, so a state written by
  older firmware is rejected on restore and devices rebuild from fresh joins.
- Matter bridge is unchanged: there is no humidity Matter endpoint in this change.

## Phase Closure Evidence

```bash
# 1) Full blocking local gate (includes target HAL test firmware build)
scripts/run_blocking_local_checks.sh

# 2) Focused Matter Phase 3 regression gate
scripts/run_matter_phase3_checks.sh

# 3) Real-gateway Matter bridge runtime smoke
GW_BASE_URL=http://192.168.178.171 \
JOIN_SECONDS=30 \
MATTER_LOOP_CYCLES=2 \
scripts/run_gateway_matter_hil_smoke.sh

# 4) Real-gateway OTA HIL smoke
GATEWAY_BASE_URL=http://192.168.178.171 \
OTA_URL=https://<ota-host>:8443/staging/<version>/zigbee_gateway.bin \
EXPECTED_VERSION=<version> \
scripts/run_gateway_ota_hil_smoke.sh

# 5) Real-gateway OTA staging HIL sign-off
GATEWAY_BASE_URL=http://192.168.178.171 \
OTA_MANIFEST_PATH=dist/ota/staging/<version>/ota-manifest.json \
LOG_PATH=gateway-ota-signoff.log \
scripts/run_gateway_ota_staging_hil.sh
```

## Key Documents

- [ARCHITECTURE.md](docs/architecture/ARCHITECTURE.md) - architecture, layers, design invariants.
- [CODING_GUIDELINES.md](docs/architecture/CODING_GUIDELINES.md) - C/C++ implementation rules.
- [ARCH_COMPLIANCE_MATRIX.md](docs/architecture/ARCH_COMPLIANCE_MATRIX.md) - machine-checkable architecture rules.
- [ADR_EXCEPTIONS.md](docs/architecture/ADR_EXCEPTIONS.md) - temporary rule exceptions.
- [TEAM_WORKFLOW.md](docs/process/TEAM_WORKFLOW.md) - team process and Definition of Done.
- [OTA_RELEASE.md](docs/releases/OTA_RELEASE.md) - OTA release packaging, promotion, key rotation, and operator checklist.
- [OTA_Implementation.md](docs/implementation/OTA_Implementation.md) - full staged gateway OTA implementation record.
- [RCP.md](docs/implementation/RCP.md) - separate RCP update plan and open work.
- [Humidity_Support.md](docs/implementation/Humidity_Support.md) - relative humidity (0x0405) support, data contract, and outstanding hardware tests.
- [Install_IDF_Py.md](docs/setup/Install_IDF_Py.md) - step-by-step `idf.py` / ESP-IDF toolchain install (manual, Installation Manager, Docker) and troubleshooting.
- [Two_Sensor_Setup.md](docs/setup/Two_Sensor_Setup.md) - flashing, pairing, five-minute local logging, and the Raspberry Pi collection diagram.
- [Using_The_Gateway.md](docs/setup/Using_The_Gateway.md) - pairing sensors (join), the reporting lifecycle, and where to see the data (Web UI, HTTP API, MQTT, Home Assistant).
- [PRODUCTION_HARDENING_PLAN.md](docs/implementation/PRODUCTION_HARDENING_PLAN.md) - approved multi-stage plan (S0-S9) for device identity, control-plane security, versioned persistence, OTA/anti-rollback and release hardening to a verifiable production baseline.
- [check_arch_invariants.sh](check_arch_invariants.sh) - local architecture gate.

## Repository Structure (Short)

```text
docs/                 - architecture, process, release, and implementation docs
main/                 - app_main and firmware entry point
components/core/      - event bus, reducer, registry, commands
components/service/   - use-case managers, orchestration
components/app_hal/   - adapters to ESP-IDF/stacks (C ABI)
components/web_ui/    - web server, routes, handlers, assets
components/mqtt_bridge/   - MQTT bridge (Phase 2)
components/matter_bridge/ - Matter bridge (Phase 3 bridge/runtime path)
test/host/            - core/service unit tests on host
test/integration/     - integration host tests for web/platform shims
test/target/          - target HAL tests for ESP32-C6
```

## Supported Device Classes

Reporting policy is resolved as `per-device override > device-class default`. Class
defaults:

| Class | Zigbee cluster | Attribute | min | max | reportable_change | capability_flags |
|---|---|---|---|---|---|---|
| Temperature | `0x0402` | `0x0000` | 5 s | 300 s | 10 (0.10 °C) | `0x01` |
| Motion / occupancy | `0x0406` | `0x0000` | 1 s | 120 s | 0 | `0x02` |
| Contact (IAS Zone) | `0x0500` | `0x0002` | 1 s | 300 s | 0 | `0x04` |
| Humidity | `0x0405` | `0x0000` | 5 s | 300 s | 100 (1.00 %RH) | `0x08` |

Measurements are stored in centi units (`int16_t`), so the value the sensor puts on the
wire is the value that is stored, published, and displayed: no rounding anywhere.

## `/api/devices` Snapshot Contract

`GET /api/devices` returns a consistent per-device snapshot. Each device object always includes:

- `short_addr`, `online`, `power_on`
- `reporting_state` (`unknown|interview_completed|binding_ready|reporting_configured|reporting_active|stale`)
- `last_report_at`, `stale`
- `temperature_c` (`number` or `null`, 0.01 °C resolution)
- `humidity_percent` (`number` or `null`, 0.01 %RH resolution)
- `occupancy` (`unknown|not_occupied|occupied`)
- `contact` object: `state`, `tamper`, `battery_low`
- `battery` object: `percent`, `voltage_mv` (`number` or `null`)
- `lqi` (`number` or `null`)
- `rssi` (`number` or `null`)
- `force_remove_armed`, `force_remove_ms_left`

## `POST /api/config/reporting` Contract

Per-device reporting override is updated asynchronously via ingress queue.

Request JSON fields:
- `short_addr` (`1..65534`)
- `endpoint` (`1..255`)
- `cluster_id` (`1..65535`)
- `min_interval_seconds` (`0..65535`)
- `max_interval_seconds` (`1..65535`, must be `>= min_interval_seconds`)
- optional: `reportable_change` (`uint32`)
- optional: `capability_flags` (`0..255`)

Behavior:
- invalid key/range payload is rejected with `400`;
- accepted payload returns `{"accepted":true}` and is applied during runtime queue drain.

## MQTT Topic Contract (Phase 2)

Stable topic naming under root `zigbee-gateway`:

- `zigbee-gateway/devices`
- `zigbee-gateway/state`
- `zigbee-gateway/devices/<short_addr>/state`
- `zigbee-gateway/devices/<short_addr>/telemetry`
- `zigbee-gateway/devices/<short_addr>/availability`
- `zigbee-gateway/devices/<short_addr>/config`
- `zigbee-gateway/devices/<short_addr>/power/set`

Implementation API: `components/mqtt_bridge/include/mqtt_topics.hpp`.

Current broker-facing policy:

- device publish QoS: `1` (`at least once`)
- retained publish: `true` for `availability`, `state`, and `telemetry`
- subscribed command topics:
  - `zigbee-gateway/devices/+/config`
  - `zigbee-gateway/devices/+/power/set`

Home Assistant MQTT Discovery:

- Discovery prefix: `homeassistant`
- Discovery payloads are published by `components/mqtt_bridge/mqtt_discovery.cpp`
- Retained discovery entities are generated per online device for:
  - power switch
  - temperature sensor (if available)
  - humidity sensor (if available)
  - occupancy binary sensor (if available)
  - contact binary sensor (if available)
  - battery sensor (if available)

Telemetry payload serializer contract:

- `temperature_c` (`number` or `null`, 0.01 °C resolution)
- `humidity_percent` (`number` or `null`, 0.01 %RH resolution)
- `occupancy` (`unknown|not_occupied|occupied`)
- `contact` object: `state`, `tamper`, `battery_low`
- `battery` object: `percent`, `voltage_mv` (`number` or `null`)
- `lqi` (`number` or `null`)
- `rssi` (`number` or `null`)
- `stale` (`boolean`)
- `timestamp_ms` (`number`)

Implementation API: `components/mqtt_bridge/include/mqtt_serializer.hpp`.

Device sync publish behavior:

- `MqttBridge::sync_snapshot(...)` publishes only relevant deltas.
- New online device: publishes `availability=online` + `state` + `telemetry`.
- Snapshot field change: publishes only changed topic (`state` or `telemetry`).
- Device removed/offline: publishes `availability=offline`.
- Publications can be drained via `MqttBridge::drain_publications(...)`.

MQTT config command ingress:

- Topic: `zigbee-gateway/devices/<short_addr>/config`
- Payload fields:
  - `endpoint`, `cluster_id`
  - `min_interval_seconds`, `max_interval_seconds`
  - optional: `reportable_change`, `capability_flags`
- Bridge maps payload to `CoreCommandType::kUpdateReportingProfile` and submits via `ServiceRuntime`.
- Input bounds are validated; repeated identical command is idempotent (no extra queued write).

MQTT power command ingress:

- Topic: `zigbee-gateway/devices/<short_addr>/power/set`
- Payload:
  - `{"power_on":true}`
  - `{"power_on":false}`
- Bridge maps payload to `CoreCommandType::kSetDevicePower` and submits through the normal async ServiceRuntime command path.
- Invalid payloads are rejected before entering runtime ingress.

MQTT transport/config contract:

- Kconfig gate: `CONFIG_ZGW_MQTT_TRANSPORT_ENABLED`
- Broker URI: `CONFIG_ZGW_MQTT_BROKER_URI`
- Client id: `CONFIG_ZGW_MQTT_CLIENT_ID`
- Optional auth:
  - `CONFIG_ZGW_MQTT_USERNAME`
  - `CONFIG_ZGW_MQTT_PASSWORD`
- Keepalive:
  - `CONFIG_ZGW_MQTT_KEEPALIVE_SEC`

MQTT runtime/read-model observability:

- Web/API exposes MQTT transport status through `GET /api/network`
- `mqtt` object fields:
  - `enabled`
  - `connected`
  - `available` (compiled into the firmware)
  - `requested` (saved preference)
  - `last_connect_error` (`none|disabled|init_failed|start_failed|subscribe_failed|stop_failed`)
  - `broker_endpoint`
- `POST /api/network/mqtt` accepts `{"enabled":false}` or `{"enabled":true}`. Poll `GET /api/network/result?request_id=<id>` to confirm that the preference was saved.
- This status is service-owned read model data, not a direct HAL/web coupling.

Matter endpoint mapping contract:

- Device classes map to stable endpoints:
  - `temperature -> 10`
  - `occupancy -> 11`
  - `contact -> 12`
- Explicit per-device mapping overrides class default mapping.

Implementation API: `components/matter_bridge/include/matter_endpoint_map.hpp`.

Matter snapshot-to-attribute bridge contract:

- `MatterBridge::set_endpoint_map(...)` installs a bounded endpoint mapping table.
- `MatterRuntimeApi::build_matter_bridge_snapshot(...)` is the narrow service-owned read-model contract consumed by Matter bridge.
- `ServiceRuntimeApi` extends `MatterRuntimeApi`, so bootstrap wiring still uses one runtime instance without exposing the full service surface to Matter bridge code.
- `MatterBridge::sync_snapshot(const service::MatterBridgeSnapshot&)` translates normalized Matter bridge snapshot devices to attribute updates.
- Snapshot identity is `short_addr`; bridge deltas are field-based and deterministic.
- Revision-only snapshot changes do not emit attribute deltas if payload fields are unchanged.
- First active device appearance emits `availability=true` and `stale` status plus class-specific attributes present in snapshot payload.
- Device disappearance emits `availability=false`.
- `MatterBridge::drain_attribute_updates(...)` returns deterministic, bounded deltas for publishing.
- Per-sync update production is bounded by `kMatterMaxUpdatesPerSync`; overflow is truncated (with warning on target) to keep runtime stable under pressure.
- Translation keeps Matter-specific transport logic out of Core; Core layout does not leak directly into Matter consumers.

Matter command ingress contract:

- `MatterBridge::post_power_command(...)` forwards power commands through `MatterRuntimeApi` (`next_operation_request_id()` + `post_command(...)`).
- Matter bridge must not mutate Core/Registry directly and must not synthesize Core events by itself.
- Attribute deltas are emitted only from snapshot payload changes, not directly from command enqueueing.

Implementation API: `components/matter_bridge/include/matter_bridge.hpp`.

Matter HAL C ABI contract:

- `hal_matter_publish_attribute_update(const hal_matter_attribute_update_t*)` is the thin C boundary for normalized sensor attribute updates.
- `hal_matter_attribute_update_t` carries only transport data (`endpoint_id`, attribute kind, scalar value fields) and contains no business policy/state machine.
- `hal_matter.c` exposes only weak-hook transport seam for platform adapters; domain lifecycle policy stays out of HAL.

Implementation API: `components/app_hal/include/hal_matter.h`.
Module notes: `components/matter_bridge/README.md`.

## Requirements

- ESP-IDF `v5.5.x` (`dependencies.lock` records `v5.5.3`);
- target: `esp32c6`;
- CMake `>=3.16`;
- Python 3 and `idf.py`;
- for host coverage: `gcovr`.

The gateway build requires an ESP32-C6 with at least 16 MB flash. The upper 8 MiB stores the local telemetry log. [Telemetry setup and export](docs/setup/Two_Sensor_Setup.md#local-telemetry-and-raspberry-pi-collection)

## Can This Be Built With Arduino IDE?

**No - this project cannot be built or flashed with Arduino IDE.** It is an ESP-IDF
project, and every layer depends on ESP-IDF behaviour that the Arduino core does not
provide:

- **Build system** - the firmware is an ESP-IDF `idf.py` project (`CMakeLists.txt` +
  `main/`, with per-component `CMakeLists.txt` files and a custom
  `partitions.csv`). Arduino IDE builds sketches (`.ino`) with the arduino-esp32 core
  and its own partition presets; it does not consume this component layout.
- **Zigbee stack** - the gateway is a Zigbee Coordinator/Router using the Espressif
  Zigbee SDK (`esp_zigbee_core.h`, `esp_zb_*`, ZBOSS) pulled in through
  `components/app_hal/idf_component.yml` (`esp-zigbee-lib`, `esp-zboss-lib`). The
  Arduino core has no Zigbee coordinator API.
- **Other IDF components** - `esp_http_server`, `esp_https_ota`, `mbedtls` with a
  custom TLS trust bundle and OTA manifest verification, `esp_wifi`, `mdns` 1.9.x,
  NVS, and FreeRTOS task wiring are all used directly.
- **Project configuration** - `sdkconfig.defaults` / `sdkconfig.defaults.esp32c6`
  (Zigbee enabled, ZCZR role, 16 MB flash, custom partition table, rollback enabled,
  MQTT Kconfig options) have no Arduino IDE equivalent.
- **Host testability** - the `core`/`service` layers are compiled on the host by
  `test/host` and `test/integration`; that is an IDF-CMake workflow too.

Use ESP-IDF instead:

```bash
source ~/esp/esp-idf/export.sh
idf.py set-target esp32c6
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

You can still use Arduino IDE as an editor for the C++ sources, but the build, flash,
and monitor steps must go through `idf.py` (or the ESP-IDF VS Code extension).

## Quick Start (Firmware Build/Flash)

```bash
# 1) Activate ESP-IDF environment (example path)
source ~/esp/esp-idf/export.sh

# 2) Set target and build firmware
idf.py set-target esp32c6
idf.py build

# 3) Flash and monitor (change port if needed)
idf.py -p /dev/ttyACM0 flash monitor
```

## Deploy To The Device (ESP-IDF)

Step-by-step, from a clean clone to a running gateway. Requires the ESP-IDF
environment (see [Requirements](#requirements)) and a USB data cable to the board.

### 1. Prepare the ESP-IDF environment

```bash
# One-time: install the toolchain and Python env for ESP-IDF v5.5.x
cd ~/esp/esp-idf && ./install.sh esp32c6

# Every new shell: activate it
source ~/esp/esp-idf/export.sh

# Sanity check
idf.py --version
```

The dependency lock records ESP-IDF `v5.5.3`. The CI container uses
`espressif/idf:release-v5.5`.

No `idf.py` yet? The full toolchain install (OS packages, `install.sh`, `export.sh`,
Installation Manager and Docker options, plus troubleshooting) is in
[Install_IDF_Py.md](docs/setup/Install_IDF_Py.md).

### 2. Configure (optional, before the first build)

Defaults come from `sdkconfig.defaults` and `sdkconfig.defaults.esp32c6`, so a fresh
build already has Zigbee enabled (coordinator/router), 16 MB flash, the custom
`partitions.csv`, OTA rollback and the MQTT Kconfig options. Adjust them with the
interactive configurator if you need to:

```bash
cd /path/to/zigbee-gateway
idf.py set-target esp32c6      # writes sdkconfig for esp32c6 (first time / after changing target)
idf.py menuconfig              # optional: MQTT broker URI/client id/credentials, debug logs
```

For a local MQTT override without touching tracked files, create
`sdkconfig.mqtt.local` - the top-level `CMakeLists.txt` picks it up automatically.

### 3. Build

```bash
idf.py build
```

This also resolves the managed components (`esp-zigbee-lib`, `esp-zboss-lib`, `mdns`)
listed in `dependencies.lock` on first run. Output lands in `build/`.

### 4. Find the serial port and flash

```bash
# Linux: the ESP32-C6 USB-serial shows up as one of these
ls /dev/ttyACM* /dev/ttyUSB*

# Deploy: flash the bootloader, partition table and app image
idf.py -p /dev/ttyACM0 flash
```

If the port is missing or permission is denied, see [Typical Issues](#typical-issues).

### 5. Monitor the first boot

```bash
idf.py -p /dev/ttyACM0 monitor
```

Exit the monitor with `Ctrl+]`. The default build starts the `bluenote` hotspot
with the initial password `bluenote` and logs `mDNS started: http://zigbee-gateway.local`.

### 6. Provision Wi-Fi and reach the UI

Join `bluenote` and open `http://192.168.4.1`. To use home Wi-Fi client mode, disable
**Zigbee Gateway → Standalone Wi-Fi hotspot** in `idf.py menuconfig` and reflash.
In client mode, select your network in the Wi-Fi panel or use the API.

```bash
curl -X POST http://zigbee-gateway.local/api/network/connect \
  -H "Content-Type: application/json" \
  -d '{"ssid":"<your-ssid>","password":"<your-password>","save_credentials":true}'
```

After connecting, the UI and API are reachable on your LAN at
`http://zigbee-gateway.local` (mDNS) or the DHCP address from your router.

### 7. Verify the deployment

```bash
# Device list (expects {"device_count":...,"devices":[...]})
curl -fsS http://zigbee-gateway.local/api/devices

# Network / MQTT transport status
curl -fsS http://zigbee-gateway.local/api/network
```

Then pair a device: open the join window and put the sensor into pairing mode.

```bash
curl -X POST http://zigbee-gateway.local/api/devices/join \
  -H "Content-Type: application/json" \
  -d '{"duration_seconds":60}'
```

### Alternative deploy paths

```bash
# Build + flash + monitor in one command
idf.py -p /dev/ttyACM0 flash monitor

# Flash only the app image, keeping an existing bootloader/partition table
idf.py -p /dev/ttyACM0 app-flash

# Erase everything first (Wi-Fi credentials, paired devices, persisted state)
idf.py -p /dev/ttyACM0 erase-flash
idf.py -p /dev/ttyACM0 flash

# Rebuild cleanly if the build tree is stale
idf.py fullclean && idf.py build
```

OTA (signed manifest, staged release) is the other way to deploy an update to a
gateway already in the field - see [OTA_RELEASE.md](docs/releases/OTA_RELEASE.md)
and the OTA HIL scripts below.

## Local Checks Before Push (Required)

```bash
# Canonical blocking local verification bundle
scripts/run_blocking_local_checks.sh
```

Strict local mode:

```bash
scripts/run_blocking_local_checks.sh --strict
```

Manual equivalent:

```bash
# Architecture invariants (blocking: high+medium)
bash ./check_arch_invariants.sh

# Host unit tests
cmake -S test/host -B build-host
cmake --build build-host --parallel
ctest --test-dir build-host --output-on-failure

# Required migration smoke
ctest --test-dir build-host --output-on-failure -R test_config_manager_migration

# Target HAL build verification
idf.py -C test/target -B build-target-tests build
```

## Test Matrix

- Host unit tests (`test/host`): core/service business logic.
- Host integration tests (`test/integration`): web handlers/routes and platform shims.
- Target HAL tests (`test/target`): HAL verification on ESP32-C6.
- HIL smoke/full: run in CI on a self-hosted runner.
- Gateway Zigbee HIL smoke (`test/hil`): real gateway reboot/join/on-off/remove scenario.
- Gateway MQTT HIL smoke (`test/hil`): real broker publish/subscribe + join/power/remove scenario.
- SNZB-02P humidity HIL smoke (`test/hil`): real device 0x0402 + 0x0405 report,
  humidity range/format, optional reporting re-apply, MQTT telemetry, HA Discovery
  humidity entity, humidity-change check, remove.
- Gateway Matter bridge runtime HIL smoke (`test/hil`): real join/command loop/remove path through Zigbee + HTTP with Matter bridge runtime feed active; this is not a target-side Matter stack smoke.

Host integration:

```bash
cmake -S test/integration -B build-integration
cmake --build build-integration --parallel
ctest --test-dir build-integration --output-on-failure
```

Target HAL build:

```bash
idf.py -C test/target -B build-target-tests set-target esp32c6
idf.py -C test/target -B build-target-tests build
```

Gateway Zigbee HIL smoke:

```bash
GW_BASE_URL=http://192.168.178.171 scripts/run_gateway_zigbee_smoke.sh
```

Gateway Matter bridge runtime HIL smoke:

```bash
GW_BASE_URL=http://192.168.178.171 \
JOIN_SECONDS=30 \
MATTER_LOOP_CYCLES=2 \
scripts/run_gateway_matter_hil_smoke.sh
```

SNZB-02P humidity HIL smoke (add `MQTT_HOST=...` to include the MQTT/Discovery checks):

```bash
GW_BASE_URL=http://192.168.178.171 \
MQTT_HOST=192.168.178.65 \
EXPECTED_MODEL=SNZB-02P \
APPLY_REPORTING=1 \
scripts/run_gateway_snzb02p_humidity_hil_smoke.sh
```

Gateway OTA HIL smoke:

```bash
GATEWAY_BASE_URL=http://192.168.178.171 \
OTA_URL=https://192.168.178.84:8443/staging/ota-hil-b/zigbee_gateway.bin \
EXPECTED_VERSION=ota-hil-b \
scripts/run_gateway_ota_hil_smoke.sh
```

Gateway OTA staging HIL:

```bash
GATEWAY_BASE_URL=http://192.168.178.171 \
OTA_MANIFEST_PATH=dist/ota/staging/ota-hil-b/ota-manifest.json \
LOG_PATH=gateway-ota-signoff.log \
scripts/run_gateway_ota_staging_hil.sh
```

OTA HIL test dependencies:
- operator machine: `bash`, `curl`, `python3`
- for local HTTPS artifact hosting: `docker` and `openssl`
- for reflashing the gateway back to the base test image: ESP-IDF `idf.py` environment plus serial access to the board, typically `/dev/ttyACM0`
- OTA artifact host reachable from the gateway over HTTPS on the same LAN
- HTTPS server with HTTP Range support; the documented local setup uses `nginx`, not Python `http.server`
- OTA server certificate whose SAN matches the exact host IP or hostname used in `OTA_URL` or in the staging manifest

OTA HIL run order:
1. Flash the base image to the device, for example `ota-hil-a`.
2. Run `run_gateway_ota_hil_smoke.sh` to validate direct URL download, reboot, and version switch.
3. Flash the base image again.
4. Run `run_gateway_ota_staging_hil.sh` with `SCENARIO=success` to validate the signed manifest flow.
5. Run `run_gateway_ota_staging_hil.sh` with `SCENARIO=tampered-signature` to validate manifest rejection.

OTA HIL notes:
- For the success path, start from an older image on the device, for example `ota-hil-a`, and only then update to `ota-hil-b`.
- If the gateway is already running the target version, rerunning the same OTA package is not a meaningful success validation.
- The artifact host must be reachable from the gateway over HTTPS from the same LAN; validating the URL in a desktop browser alone is not sufficient.
- The server certificate must match the exact OTA host used by the device, including the IP or hostname in SAN.
- `run_gateway_ota_hil_smoke.sh` validates the direct firmware URL path.
- `run_gateway_ota_staging_hil.sh` validates the signed packaged manifest path and is the preferred release-signoff flow.
- Full OTA HIL setup details, including local HTTPS hosting, are documented in [test/hil/README.md](test/hil/README.md).

Matter Phase 3 focused local gate:

```bash
scripts/run_matter_phase3_checks.sh
```

## Code Coverage (Core + Service)

```bash
cmake -S test/host -B build-host \
  -DCMAKE_CXX_FLAGS="--coverage" \
  -DCMAKE_C_FLAGS="--coverage" \
  -DCMAKE_EXE_LINKER_FLAGS="--coverage"
cmake --build build-host --parallel
ctest --test-dir build-host --output-on-failure

gcovr --root . --object-directory build-host \
  --filter 'components/core/.*' \
  --filter 'components/service/.*' \
  --exclude '.*CMakeFiles.*' \
  --gcov-ignore-errors=no_working_dir_found \
  --print-summary
```

HTML report (local):

```bash
mkdir -p coverage-report
gcovr --root . --object-directory build-host \
  --filter 'components/core/.*' \
  --filter 'components/service/.*' \
  --exclude '.*CMakeFiles.*' \
  --gcov-ignore-errors=no_working_dir_found \
  --html-details coverage-report/index.html
```

## CI

Main pipeline: [.github/workflows/ci.yml](.github/workflows/ci.yml)

Blocking jobs for merge:
- `firmware-build`
- `host-tests`
- `reporting-regression`
- `target-hal-tests-build`
- `target-hal-tests-hil-smoke`
- `architecture-invariants`
- `static-analysis`

### Reporting Regression Gate

`reporting-regression` is a dedicated blocking CI job for reporting lifecycle stability.

It runs the host regression subset:
- `test_service_reporting_manager`
- `test_service_reporting_retry`
- `test_service_reporting_stale`
- `test_service_reporting_flow`
- `test_service_reporting_profiles`
- `test_service_reporting_semantics`
- `test_service_reporting_faults`

## Typical Issues

```bash
# Full host test rebuild if incremental build is broken
rm -rf build-host
cmake -S test/host -B build-host
cmake --build build-host --parallel
```

If `idf.py flash` does not see the port, check the current serial device (`/dev/ttyACM*` or `/dev/ttyUSB*`) and access permissions.

## License

This project is licensed under **GNU Affero General Public License v3.0** (`AGPL-3.0-only`).

Full text: [LICENSE](LICENSE).
