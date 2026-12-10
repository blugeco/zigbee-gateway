<!-- SPDX-License-Identifier: AGPL-3.0-only -->
<!-- Copyright (C) 2026 Alex.K. -->

# Relative Humidity Measurement Support (0x0405)

Implementation record for humidity telemetry on the ESP32-C6 Zigbee Gateway.
Target device for hardware validation: **SONOFF SNZB-02P**.

---

## 1. Scope

- Read the standard **Relative Humidity Measurement** cluster `0x0405`,
  attribute **MeasuredValue** `0x0000`.
- Normalize the raw value (hundredths of a percent) into a domain telemetry
  event, store it in Core state, and propagate it through Service read models
  to the HTTP API, the MQTT telemetry payload and Home Assistant MQTT
  Discovery.
- Keep temperature (`0x0402`), battery (`0x0001`), occupancy (`0x0406`) and
  contact (`0x0500`) behavior unchanged.
- No new HAL-to-web or HAL-to-MQTT dependency: humidity follows the existing
  `HAL raw report -> Service normalize -> Core state -> Service DTO -> Web/MQTT`
  path only.

---

## 2. Data Contract

| Property | Value |
|---|---|
| Zigbee cluster | `0x0405` (Relative Humidity Measurement) |
| Zigbee attribute | `0x0000` (MeasuredValue), ZCL type `uint16` |
| Wire resolution | 0.01 %RH (hundredths of a percent) |
| Valid range | `0` .. `10000` == `0.00` .. `100.00 %RH` |
| ZCL invalid marker | `0xFFFF` |
| Core field | `CoreDeviceRecord::humidity_centi_percent` (`int16_t`) + `has_humidity` |
| HTTP field | `humidity_percent` (`number`, two decimals, or `null`) |
| MQTT field | `humidity_percent` (`number`, two decimals, or `null`) |
| HA entity | `sensor`, `device_class: humidity`, unit `%`, `state_class: measurement` |

Temperature keeps the same shape (`temperature_centi_c` -> `temperature_c`,
two decimals). Both measurements carry a decimal place and both are
represented in centi units end to end, so **no rounding happens anywhere in the
gateway**: the value the sensor puts on the wire is the value that is stored,
published and displayed.

### Normalization rules (Service layer)

`ServiceRuntime::decode_humidity_centi_percent()` (`components/service/service_runtime.cpp`):

1. Payload length must be exactly 2 bytes, otherwise the report is dropped
   (`post_zigbee_attribute_report_raw()` returns `false`, no event is queued).
2. `0xFFFF` -> `telemetry_valid = false` (humidity becomes *unavailable*, not
   `100.00 %`).
3. `> 10000` -> `telemetry_valid = false`. Out-of-range values are rejected,
   never clamped into a plausible-looking reading.
4. Anything else -> `telemetry_valid = true`, value passed through unchanged.

`0` is a valid reading. Core additionally clamps defensively to `0..10000`
(`core_reducer.cpp`) so a malformed normalized value can never overflow the
stored field.

### Independence

Temperature and humidity are separate telemetry events
(`CoreTelemetryKind::kTemperatureCentiC` and
`CoreTelemetryKind::kHumidityCentiPercent`). Each updates only its own field
pair, so:

- a device that reports only temperature still works (humidity stays `null`);
- a device that reports only humidity works (temperature stays `null`);
- an invalid humidity report clears humidity and leaves temperature untouched
  (and vice versa).

---

## 3. Reporting Policy

`ConfigManager::ReportingDeviceClass` gained `kHumidity` (index 3,
`kReportingDeviceClassCount = 4`) and `ReportingManager::classify_device_class()`
maps cluster `0x0405` to it.

Default class policy (`default_policy_for_class`):

| Class | Cluster | min | max | reportable_change | capability_flags |
|---|---|---|---|---|---|
| Temperature | `0x0402` | 5 s | 300 s | `10` (0.10 °C) | `0x01` |
| Motion | `0x0406` | 1 s | 120 s | `0` | `0x02` |
| Contact | `0x0500` | 1 s | 300 s | `0` | `0x04` |
| **Humidity** | **`0x0405`** | **5 s** | **300 s** | **`100` (1.00 %RH)** | **`0x08`** |

Per-device overrides via `POST /api/config/reporting` and the MQTT
`.../config` topic keep priority over the class default, unchanged.

---

## 4. Propagation Path

```text
hal_zigbee_raw_attribute_report_t (cluster 0x0405, attr 0x0000, 2-byte payload)
  -> service::hal_event_adapter  (on_attribute_report_raw)
  -> ServiceRuntime::post_zigbee_attribute_report_raw
       decode_humidity_centi_percent()  -> validate / reject
       CoreEvent{kDeviceTelemetryUpdated, kHumidityCentiPercent}
  -> core_reduce  -> CoreDeviceRecord{humidity_centi_percent, has_humidity}
  -> service read models
       DevicesApiSnapshot      -> GET /api/devices  ("humidity_percent")
       MqttBridgeSnapshot      -> telemetry topic   ("humidity_percent")
                               -> HA discovery      (humidity sensor entity)
```

Changed files:

| Layer | File | Change |
|---|---|---|
| Core | `components/core/include/core_events.hpp` | `CoreTelemetryKind::kHumidityCentiPercent` |
| Core | `components/core/include/core_state.hpp` | `humidity_centi_percent`, `has_humidity` |
| Core | `components/core/core_reducer.cpp` | humidity branch (set / clear / clamp) |
| Service | `components/service/service_runtime.cpp` | `decode_humidity_centi_percent()`, 0x0405 branch |
| Service | `components/service/include/config_manager.hpp`, `config_manager.cpp` | `ReportingDeviceClass::kHumidity` + default policy |
| Service | `components/service/reporting_manager.cpp` | `0x0405 -> kHumidity` classification |
| Service | `components/service/include/service_runtime_api.hpp` | humidity fields on `DevicesApiDeviceSnapshot`, `MqttBridgeDeviceSnapshot` |
| Service | `components/service/bridge_snapshot_builder.cpp`, `devices_api_snapshot_builder.cpp` | field mapping |
| Web | `components/web_ui/include/web_dto.hpp`, `web_handlers_device.cpp` | `humidity_percent` in `/api/devices` |
| Web | `components/web_ui/assets/app.js` | `H: xx.xx %` in the telemetry cell |
| MQTT | `components/mqtt_bridge/include/mqtt_serializer.hpp`, `mqtt_serializer.cpp` | `humidity_percent` in telemetry |
| MQTT | `components/mqtt_bridge/mqtt_device_sync.cpp` | delta detection + snapshot mapping |
| MQTT | `components/mqtt_bridge/mqtt_discovery.cpp` | `build_humidity_discovery()`, `discovery_schema_changed()` |

Matter bridge is intentionally unchanged: no humidity Matter endpoint was in
scope for this change, and its snapshot DTO is untouched.

### Persistence note

The persisted Core state blob (`StatePersistenceCoordinator`) is versioned and
length-checked (`kPersistedCoreStateVersion`, `sizeof(CoreState)`). Because
`CoreDeviceRecord` grew, a blob written by an older firmware is rejected on
restore (logged as "restore skipped") and the gateway rebuilds device state from
fresh joins/reports. No migration code is required.

---

## 5. Tests

Host unit (`test/host`):

- `test_core_reducer` — humidity set/clear, independence from temperature,
  no revision bump on identical values, defensive clamp.
- `test_service_reporting_semantics` — `0x0405/0x0000` decode (`0x128E` ->
  `47.50 %RH`), `0xFFFF` invalid marker, out-of-range `10001` rejected,
  malformed 1-byte payload dropped, boundaries `0` and `10000`, non-measured
  attribute (`0x0001`) ignored, temperature-only device unaffected.
- `test_service_reporting_profiles` — humidity class default policy and that the
  temperature default is unchanged.
- `test_mqtt_serializer` — `humidity_percent` formatting (two decimals,
  `0.00` / `0.05` / `100.00`, `null` when absent).
- `test_mqtt_discovery` — humidity entity published only when the device has
  humidity; temperature-only and humidity-only devices; schema-change detection;
  bounded capacity.
- `test_mqtt_device_sync` — humidity-only change publishes telemetry; humidity
  disappearing publishes `null`.

Host integration (`test/integration`):

- `test_integration_web_handlers_device` — `/api/devices` contains
  `"humidity_percent":47.50` next to `"temperature_c":21.50`.

Target (`test/target`):

- `test_reporting_flow` — a `0x0405` raw report travels the HAL raw-report path
  and reaches the callback unchanged.

Local results at the time of writing:

- `ctest --test-dir build-host` — 73/73 passed.
- `ctest --test-dir build-integration` — 7/7 passed.
- `check_arch_invariants.sh` — PASSED (high=0, medium=0).

---

## 6. Outstanding Hardware Tests (HIL / bench)

Not yet performed — these require a physical SNZB-02P and the ESP32-C6 gateway.
They are the remaining acceptance evidence for this feature.

`scripts/run_gateway_snzb02p_humidity_hil_smoke.sh` automates items 2-6 and 9 below
(join, identity, first 0x0402 + 0x0405 report, range/format checks, optional
reporting-profile re-apply, MQTT telemetry, HA Discovery entity, interactive humidity
change, and remove). See `test/hil/README.md` for the operator commands. The script was
exercised end to end against a mock gateway API (pass path plus two negative paths:
a device whose humidity never arrives, and a device sending an out-of-range value), but
it has not been run against real hardware yet.

1. **Firmware build on the pinned toolchain.** Local ESP-IDF on this machine is
   `v5.5.3` with an unprovisioned Python env; the CI container is
   `espressif/idf:release-v5.5`. Confirm `idf.py set-target esp32c6 && idf.py build`
   and `idf.py -C test/target -B build-target-tests build` pass in CI (or after
   running the ESP-IDF install script locally).
2. **Join + interview of the SNZB-02P.** Confirm the device joins, the identity
   read resolves `manufacturer`/`model`, and the reporting lifecycle reaches
   `reporting_active`.
3. **0x0405 reporting configuration.** Verify the humidity class default
   (min 5 s / max 300 s / change 100) is applied to endpoint 1, cluster
   `0x0405`, attribute `0x0000` on real hardware, and that the device accepts it.
4. **First humidity report + HTTP/MQTT output.** Compare `humidity_percent` in
   `GET /api/devices` and on
   `zigbee-gateway/devices/<short_addr>/telemetry` against the value shown by a
   reference sensor in the same room (expect agreement within the device's
   stated accuracy, not exact equality).
5. **HA discovery entity.** Confirm `homeassistant/sensor/zigbee_gateway/zgw_<addr>_humidity/config`
   is published retained, Home Assistant creates the humidity entity, and its
   value tracks the device.
6. **Invalid / unavailable readings on real hardware.** Provoke (or observe) a
   `0xFFFF` report and confirm the entity becomes unavailable/`null` rather than
   reporting `100 %`.
7. **Coexistence.** With a temperature-only device and an SNZB-02P joined at the
   same time, confirm each device reports only its own measurements and that
   battery/occupancy/contact devices are unaffected.
8. **Long-run stability.** Several hours of reporting: no telemetry storms from
   humidity deltas, no MQTT publication overflow, stable RAM.
9. **Reboot/persistence.** After a gateway reboot, confirm humidity is restored
   or re-reported correctly (see the persistence note in section 4).

---

## 7. Rollback

The change is additive: removing the `0x0405` branch from
`post_zigbee_attribute_report_raw()` disables humidity ingestion, and the DTO
fields simply remain unset (`null` in API/MQTT). No data migration or config
schema change is involved (`kCurrentSchemaVersion` is unchanged).
