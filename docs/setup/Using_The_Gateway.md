<!-- SPDX-License-Identifier: AGPL-3.0-only -->
<!-- Copyright (C) 2026 Alex.K. -->

# Using The Gateway: Pairing Sensors And Reading Data

This is the day-to-day operator guide for a flashed ESP32-C6 gateway: how to get it on
your network, how to pair Zigbee sensors, and where to see the measurements (Web UI,
HTTP API, MQTT, Home Assistant).

For the build/flash steps see the README section **"Deploy To The Device (ESP-IDF)"**.

---

## 0. Prerequisites

- Gateway flashed and booting (`idf.py -p /dev/ttyACM0 flash monitor`).
- A Zigbee sensor that supports the clusters the gateway reads:

| Measurement | Cluster | Attribute | Example devices |
|---|---|---|---|
| Temperature | `0x0402` | `0x0000` | SONOFF SNZB-02P/SNZB-02D, Aqara WSDCGQ11LM |
| Relative humidity | `0x0405` | `0x0000` | SONOFF SNZB-02P, Aqara WSDCGQ11LM |
| Occupancy | `0x0406` | `0x0000` | motion sensors (e.g. SONOFF SNZB-03, Aqara RTCGQ11LM) |
| Contact (IAS Zone) | `0x0500` | `0x0002` | door/window sensors (e.g. SONOFF SNZB-04) |
| Battery | `0x0001` / IAS zone | `0x0021` / zone status | most battery sensors |

- Optional: an MQTT broker (e.g. Mosquitto) on your LAN, and Home Assistant if you want
  automatic entity creation.

---

## Standalone hotspot

The default build starts the **`bluenote`** hotspot at power-on, with the initial password **`bluenote`**. Join it and open `http://192.168.4.1`. The hotspot shuts down after ten minutes with no connected devices. Hold **BOOT** for two seconds while the board is running to start it again. Zigbee and telemetry logging continue while Wi-Fi is off.

### Change the hotspot password

`POST /api/network/hotspot/password` accepts the current password, a single newline, and the replacement password. Each password must contain 8–63 printable ASCII characters. The gateway saves the new password in NVS and uses it the next time the hotspot starts, including after a reboot. The current session stays connected so you can check that the save succeeded.

```bash
gateway=http://192.168.4.1
read -r -s -p 'Current hotspot password: ' current_password
printf '\n'
read -r -s -p 'New hotspot password: ' new_password
printf '\n'
printf '%s\n%s' "$current_password" "$new_password" | curl --fail-with-body \
  --header 'Content-Type: application/octet-stream' --data-binary @- \
  "$gateway/api/network/hotspot/password"
unset current_password new_password
```

Use the returned `request_id` to query `GET /api/network/result?request_id=<id>`. Wait for `"ready":true` and `"ok":true` before restarting the hotspot and reconnecting with the new password.

## 1. Connect to home Wi-Fi in client mode

To use this mode, disable **Zigbee Gateway → Standalone Wi-Fi hotspot** in `idf.py menuconfig` and reflash.

1. The gateway starts an access point named **`bluenote`** when no home Wi-Fi credentials are saved. The initial hotspot password is **`bluenote`**.
2. Connect your phone/laptop to that AP.
3. Open `http://zigbee-gateway.local` (mDNS). If that name does not resolve, use the
   AP gateway IP shown in the serial log.
4. In the **Network** card, scan for your Wi-Fi, enter the password and connect. Or via API:

```bash
curl -X POST http://zigbee-gateway.local/api/network/connect \
  -H "Content-Type: application/json" \
  -d '{"ssid":"<your-ssid>","password":"<your-password>","save_credentials":true}'
```

5. The credentials are stored in NVS, so after a reboot the gateway reconnects by
   itself and no longer starts the provisioning AP. Reach it at
   `http://zigbee-gateway.local` or its DHCP address.

Optional but recommended for MQTT: set the broker in the build configuration
(`idf.py menuconfig` -> **Zigbee Gateway** -> MQTT transport: broker URI, client id,
credentials, keepalive), then rebuild and flash. The Network card shows
`enabled` / `connected` / `last error` / `broker endpoint` so you can confirm it.

---

If you use the gateway without a Home Assistant MQTT broker, select **Disable Home Assistant / MQTT** in the **Network** card. The gateway stops its MQTT client and saves the setting across restarts. Use **Enable Home Assistant / MQTT** in the same card to reconnect later.

## 2. Pair a sensor (join)

The gateway is a Zigbee coordinator. It only accepts new devices while the **join
window** is open.

### Via the Web UI

1. Open the gateway page.
2. In the **Devices** card, set **Join Window (seconds)** (30-60 s is comfortable for a
   battery sensor) and click **Join Device**.
3. Put the sensor into pairing mode (usually hold its button ~5 s until the LED blinks).
4. The device appears in the Devices table. The window closes automatically after the
   first successful join.

### Via the API

```bash
# 1) open the join window (default 30 s, max 255 s)
curl -X POST http://zigbee-gateway.local/api/devices/join \
  -H "Content-Type: application/json" -d '{"duration_seconds":60}'

# 2) put the sensor into pairing mode now

# 3) watch for it to appear
watch -n 2 'curl -fsS http://zigbee-gateway.local/api/devices'
```

Opening a second window while one is still open returns `409 join_window_already_open`
with the remaining seconds.

### What happens behind the scenes

For each new device the gateway walks a reporting lifecycle you can see in the
`reporting_state` field:

```text
unknown -> interview_completed -> binding_ready -> reporting_configured -> reporting_active
```

- **interview**: reads the device identity (`manufacturer`, `model`) and its endpoints/clusters.
- **bind**: binds the measurement clusters to the gateway so reports are delivered to it.
- **configure reporting**: applies the class default (or your per-device override) so
  the sensor reports on change and at a max interval.
- **reporting_active**: normal operation. If the device goes quiet longer than its
  maximum interval the gateway marks it `stale`.

Class defaults applied on join:

| Class | Cluster | min | max | reportable_change |
|---|---|---|---|---|
| Temperature | `0x0402` | 5 s | 300 s | 10 (0.10 °C) |
| Humidity | `0x0405` | 5 s | 300 s | 100 (1.00 %RH) |
| Motion | `0x0406` | 1 s | 120 s | on change |
| Contact | `0x0500` | 1 s | 300 s | on change |

To change them for one device:

```bash
curl -X POST http://zigbee-gateway.local/api/config/reporting \
  -H "Content-Type: application/json" \
  -d '{"short_addr":4711,"endpoint":1,"cluster_id":1029,
       "min_interval_seconds":10,"max_interval_seconds":600,"reportable_change":50}'
```

(`1029` = `0x0405` humidity, `1026` = `0x0402` temperature.)

---

## 3. See the data

### Web UI

The **Devices** table shows, per device: short address, health (online/stale),
power state, reporting state, and telemetry - `T: 21.50 °C` and `H: 47.50 %` once
the sensor has reported. Battery, LQI and RSSI are included in the API view.

### HTTP API

```bash
curl -fsS http://zigbee-gateway.local/api/devices
```

Each device object:

```json
{
  "short_addr": 4711,
  "online": true,
  "reporting_state": "reporting_active",
  "stale": false,
  "temperature_c": 21.50,
  "humidity_percent": 47.50,
  "occupancy": "unknown",
  "contact": { "state": "open", "tamper": false, "battery_low": false },
  "battery": { "percent": 100, "voltage_mv": 3000 },
  "lqi": 200, "rssi": -60,
  "identity_status": "ok", "manufacturer": "eWeLink", "model": "SNZB-02P"
}
```

`temperature_c` and `humidity_percent` are numbers with two decimals, or `null` when
the device has not reported that measurement (or reported an invalid value).

### MQTT

With the MQTT transport enabled, the gateway publishes retained state:

```bash
# live telemetry stream for every device
mosquitto_sub -h <broker> -v -t 'zigbee-gateway/devices/+/telemetry'

# one device's retained telemetry
mosquitto_sub -h <broker> -C 1 -t 'zigbee-gateway/devices/4711/telemetry'
```

Payload:

```json
{"temperature_c":21.50,"humidity_percent":47.50,"occupancy":"unknown",
 "contact":{"state":"open","tamper":false,"battery_low":false},
 "battery":{"percent":100,"voltage_mv":3000},"lqi":200,"rssi":-60,
 "stale":false,"timestamp_ms":123456}
```

Topics per device (`zigbee-gateway` root):

- `devices/<addr>/telemetry` - measurements (retained)
- `devices/<addr>/state` - `{"power_on":true|false}` (retained)
- `devices/<addr>/availability` - `online` / `offline` (retained)
- `devices/<addr>/config` - subscribe side: send a reporting profile
- `devices/<addr>/power/set` - subscribe side: `{"power_on":true}`

Commands from MQTT:

```bash
mosquitto_pub -h <broker> -t 'zigbee-gateway/devices/4711/power/set' -m '{"power_on":true}'
mosquitto_pub -h <broker> -t 'zigbee-gateway/devices/4711/config' \
  -m '{"endpoint":1,"cluster_id":1029,"min_interval_seconds":10,"max_interval_seconds":600}'
```

### Home Assistant

With the MQTT integration configured, entities are created automatically by MQTT
Discovery (prefix `homeassistant`, retained):

- `sensor` - temperature (`device_class: temperature`)
- `sensor` - humidity (`device_class: humidity`, `%`)
- `sensor` - battery
- `binary_sensor` - occupancy / contact
- `switch` - power

Look for entities named `ZGW <short_addr>` in Home Assistant. They only appear for
measurements the device actually supports, so a temperature-only sensor gets no
humidity entity. Values track the telemetry topic, and the entity goes unavailable
when the device's availability topic reports `offline`.

### Automated end-to-end check

```bash
GW_BASE_URL=http://zigbee-gateway.local \
MQTT_HOST=<broker-ip> \
EXPECTED_MODEL=SNZB-02P \
APPLY_REPORTING=1 \
scripts/run_gateway_snzb02p_humidity_hil_smoke.sh
```

This joins a device, waits for the first temperature + humidity report, checks the
value format and range, verifies the MQTT telemetry and the Home Assistant discovery
entity, and optionally re-applies the humidity reporting profile.

---

## 4. Managing paired devices

```bash
# remove a device (asynchronous)
curl -X POST http://zigbee-gateway.local/api/devices/remove \
  -H "Content-Type: application/json" -d '{"short_addr":4711}'
```

Force-remove (for a device that will not answer, e.g. battery pulled):

```bash
curl -X POST http://zigbee-gateway.local/api/devices/remove \
  -H "Content-Type: application/json" \
  -d '{"short_addr":4711,"force_remove":true,"force_remove_timeout_ms":15000}'
```

---

## 5. When a sensor does not show up

| Symptom | Check |
|---|---|
| No new row after joining | Was the join window open **before** you put the sensor in pairing mode? Is the sensor in range and in pairing mode (LED blinking)? |
| Row appears, `reporting_state` stuck before `reporting_active` | Serial log shows interview/bind/configure results. Battery sensors sometimes need a wake-up press; retry the join. |
| Row present but `temperature_c`/`humidity_percent` are `null` | The device has not sent that measurement yet (battery sensors report on change and on max interval), or it sent `0xFFFF`/an out-of-range value, which is treated as unavailable. Wait for the max interval (300 s by default) or trigger a change. |
| `stale: true` | No report within the expected interval. Check RSSI/LQI, distance, and the reporting profile. |
| Works in HTTP but not in Home Assistant | MQTT not connected (see the Network card), or the broker/HA discovery prefix differs. |
| `join_window_already_open` | Wait for the current window to close, or use the seconds reported in the error. |
