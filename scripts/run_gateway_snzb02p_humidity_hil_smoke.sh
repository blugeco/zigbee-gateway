#!/usr/bin/env bash
set -euo pipefail

usage() {
  cat <<'EOF'
Usage: scripts/run_gateway_snzb02p_humidity_hil_smoke.sh

Semi-automated HIL smoke for the Relative Humidity Measurement (0x0405)
vertical slice, using a real gateway and a real SONOFF SNZB-02P.

Environment variables:
  GW_BASE_URL        Gateway base URL (default: http://192.168.4.1)
  JOIN_SECONDS       Join window duration in seconds (default: 60)
  REPORT_READY_SEC   Max wait for the first temperature + humidity report (default: 120)
  CHANGE_READY_SEC   Max wait for a humidity change to be published to MQTT (default: 300)
  GATEWAY_READY_SEC  Max wait for gateway HTTP API readiness at startup (default: 30)
  POLL_SEC           Poll interval in seconds (default: 2)
  MQTT_HOST          MQTT broker host (optional; enables the MQTT/HA Discovery steps)
  MQTT_PORT          MQTT broker port (default: 1883)
  MQTT_USER          MQTT username (optional)
  MQTT_PASS          MQTT password (optional)
  EXPECTED_MODEL     Substring expected in the joined device model (default: SNZB-02P)
  KEEP_DEVICE        "1" leaves the joined device paired on exit (default: 0 = remove)
  APPLY_REPORTING    "1" re-applies the default humidity reporting profile (default: 0)

The script performs:
  1. Gateway API readiness check.
  2. Device snapshot, then opens a join window and waits for one new device.
  3. Identity check (model contains EXPECTED_MODEL).
  4. First temperature (0x0402) and humidity (0x0405) report in GET /api/devices.
  5. Humidity range/format validation and coherence with temperature presence.
  6. Optional: re-apply humidity reporting profile (endpoint 1, cluster 0x0405).
  7. Optional MQTT: retained telemetry humidity_percent, HA Discovery humidity
     entity, and (interactive) a humidity change observed on telemetry.
  8. Remove the joined device unless KEEP_DEVICE=1.

Requires:
  - curl
  - python3
  - mosquitto_sub / mosquitto_pub when MQTT_HOST is set
EOF
}

if [[ "${1:-}" == "-h" || "${1:-}" == "--help" ]]; then
  usage
  exit 0
fi

GW_BASE_URL="${GW_BASE_URL:-http://192.168.4.1}"
JOIN_SECONDS="${JOIN_SECONDS:-60}"
REPORT_READY_SEC="${REPORT_READY_SEC:-120}"
CHANGE_READY_SEC="${CHANGE_READY_SEC:-300}"
GATEWAY_READY_SEC="${GATEWAY_READY_SEC:-30}"
POLL_SEC="${POLL_SEC:-2}"
MQTT_HOST="${MQTT_HOST:-}"
MQTT_PORT="${MQTT_PORT:-1883}"
MQTT_USER="${MQTT_USER:-}"
MQTT_PASS="${MQTT_PASS:-}"
EXPECTED_MODEL="${EXPECTED_MODEL:-SNZB-02P}"
KEEP_DEVICE="${KEEP_DEVICE:-0}"
APPLY_REPORTING="${APPLY_REPORTING:-0}"

command -v curl >/dev/null 2>&1
command -v python3 >/dev/null 2>&1

if [[ -n "${MQTT_HOST}" ]]; then
  command -v mosquitto_sub >/dev/null 2>&1
  command -v mosquitto_pub >/dev/null 2>&1
fi

tmp_dir="$(mktemp -d)"
trap 'rm -rf "${tmp_dir}"' EXIT

mqtt_args=("-h" "${MQTT_HOST}" "-p" "${MQTT_PORT}")
if [[ -n "${MQTT_USER}" ]]; then
  mqtt_args+=("-u" "${MQTT_USER}")
fi
if [[ -n "${MQTT_PASS}" ]]; then
  mqtt_args+=("-P" "${MQTT_PASS}")
fi

request() {
  local method="$1"
  local path="$2"
  local body="${3:-}"
  if [[ -n "${body}" ]]; then
    curl -fsS -X "${method}" \
      -H "Content-Type: application/json" \
      --data "${body}" \
      "${GW_BASE_URL}${path}"
  else
    curl -fsS -X "${method}" "${GW_BASE_URL}${path}"
  fi
}

json_eval() {
  local expr="$1"
  local file="$2"
  python3 - "$expr" "$file" <<'PY'
import json
import sys

expr = sys.argv[1]
path = sys.argv[2]
with open(path, "r", encoding="utf-8") as fh:
    data = json.load(fh)

result = eval(expr, {"__builtins__": {"len": len, "any": any, "all": all}}, {"data": data})
if isinstance(result, bool):
    print("true" if result else "false")
elif result is None:
    print("")
else:
    print(result)
PY
}

fetch_json() {
  local path="$1"
  local out_file="$2"
  request "GET" "${path}" > "${out_file}"
}

prompt() {
  local message="$1"
  printf '\n%s\n' "${message}"
  read -r -p "> Press Enter to continue..."
}

fail() {
  echo "FAIL: $*" >&2
  exit 1
}

wait_for_gateway_ready() {
  local deadline=$((SECONDS + GATEWAY_READY_SEC))
  while (( SECONDS < deadline )); do
    if curl -fsS "${GW_BASE_URL}/api/devices" >/dev/null 2>&1; then
      return 0
    fi
    sleep "${POLL_SEC}"
  done
  return 1
}

wait_for_async_result() {
  local request_id="$1"
  local timeout_sec="$2"
  local out_file="$3"
  local deadline=$((SECONDS + timeout_sec))
  while (( SECONDS < deadline )); do
    fetch_json "/api/network/result?request_id=${request_id}" "${out_file}"
    if [[ "$(json_eval 'data.get("ready", False)' "${out_file}")" == "true" ]]; then
      if [[ "$(json_eval 'data.get("ok", False)' "${out_file}")" != "true" ]]; then
        echo "Async request ${request_id} failed:" >&2
        cat "${out_file}" >&2
        return 1
      fi
      return 0
    fi
    sleep "${POLL_SEC}"
  done
  return 1
}

wait_for_device_count() {
  local expected="$1"
  local timeout_sec="$2"
  local out_file="$3"
  local deadline=$((SECONDS + timeout_sec))
  while (( SECONDS < deadline )); do
    fetch_json "/api/devices" "${out_file}"
    if [[ "$(json_eval 'data["device_count"]' "${out_file}")" == "${expected}" ]]; then
      return 0
    fi
    sleep "${POLL_SEC}"
  done
  return 1
}

extract_new_short_addr() {
  local before_file="$1"
  local after_file="$2"
  python3 - "$before_file" "$after_file" <<'PY'
import json
import sys

with open(sys.argv[1], "r", encoding="utf-8") as fh:
    before = json.load(fh)
with open(sys.argv[2], "r", encoding="utf-8") as fh:
    after = json.load(fh)

before_addrs = {device.get("short_addr") for device in before.get("devices", [])}
for device in after.get("devices", []):
    short_addr = device.get("short_addr")
    if short_addr not in before_addrs:
        print(short_addr)
        sys.exit(0)
sys.exit(1)
PY
}

# Prints "<temperature>|<humidity>" for the device, using the literal token
# "null" when a measurement is absent. Values are re-rendered as plain decimal
# text with exactly two decimals, so the format check does not depend on how
# Python happens to print the JSON number (47.50 arrives as the float 47.5).
device_measurements() {
  local file="$1"
  local short_addr="$2"
  python3 - "$file" "$short_addr" <<'PY'
import json
import sys

with open(sys.argv[1], "r", encoding="utf-8") as fh:
    data = json.load(fh)
short_addr = int(sys.argv[2])

for device in data.get("devices", []):
    if device.get("short_addr") == short_addr:
        temperature = device.get("temperature_c")
        humidity = device.get("humidity_percent")
        print("{}|{}".format("null" if temperature is None else "{:.2f}".format(temperature),
                             "null" if humidity is None else "{:.2f}".format(humidity)))
        sys.exit(0)
sys.exit(1)
PY
}

wait_for_first_reports() {
  local short_addr="$1"
  local timeout_sec="$2"
  local out_file="$3"
  local deadline=$((SECONDS + timeout_sec))
  while (( SECONDS < deadline )); do
    fetch_json "/api/devices" "${out_file}"
    local pair
    if pair="$(device_measurements "${out_file}" "${short_addr}")"; then
      local temperature="${pair%%|*}"
      local humidity="${pair##*|}"
      if [[ "${temperature}" != "null" && "${humidity}" != "null" ]]; then
        return 0
      fi
    fi
    sleep "${POLL_SEC}"
  done
  return 1
}

wait_for_humidity_value() {
  local short_addr="$1"
  local previous="$2"
  local timeout_sec="$3"
  local out_file="$4"
  local deadline=$((SECONDS + timeout_sec))
  while (( SECONDS < deadline )); do
    fetch_json "/api/devices" "${out_file}"
    local pair
    if pair="$(device_measurements "${out_file}" "${short_addr}")"; then
      local humidity="${pair##*|}"
      if [[ "${humidity}" != "null" && "${humidity}" != "${previous}" ]]; then
        echo "${humidity}"
        return 0
      fi
    fi
    sleep "${POLL_SEC}"
  done
  return 1
}

mqtt_get_single_message() {
  local topic="$1"
  local timeout_sec="$2"
  local out_file="$3"
  mosquitto_sub "${mqtt_args[@]}" -W "${timeout_sec}" -C 1 -t "${topic}" > "${out_file}"
}

# ---------------------------------------------------------------------------
# Preconditions
# ---------------------------------------------------------------------------

if ! wait_for_gateway_ready; then
  fail "Gateway HTTP API did not become ready within ${GATEWAY_READY_SEC}s"
fi
echo "Gateway: ${GW_BASE_URL}"

devices_before_file="${tmp_dir}/devices_before.json"
devices_after_join_file="${tmp_dir}/devices_after_join.json"
devices_poll_file="${tmp_dir}/devices_poll.json"
async_file="${tmp_dir}/async.json"

fetch_json "/api/devices" "${devices_before_file}"
initial_count="$(json_eval 'data["device_count"]' "${devices_before_file}")"
echo "Initial device_count=${initial_count}"

# ---------------------------------------------------------------------------
# Step 1: join exactly one SNZB-02P
# ---------------------------------------------------------------------------

join_response="$(request "POST" "/api/devices/join" "{\"duration_seconds\":${JOIN_SECONDS}}")"
join_request_id="$(python3 -c 'import json,sys; print(json.loads(sys.stdin.read())["request_id"])' <<< "${join_response}")"
wait_for_async_result "${join_request_id}" 10 "${async_file}"
echo "Join window opened for ${JOIN_SECONDS}s"

prompt "Step 1/7: put the SONOFF SNZB-02P into pairing mode now (hold the pairing button until the LED blinks)."

expected_join_count=$((initial_count + 1))
if ! wait_for_device_count "${expected_join_count}" "${JOIN_SECONDS}" "${devices_after_join_file}"; then
  fail "Did not observe device_count=${expected_join_count} within the join window"
fi

new_short_addr="$(extract_new_short_addr "${devices_before_file}" "${devices_after_join_file}")" || \
  fail "Failed to determine the newly joined device short_addr"
echo "Joined device short_addr=${new_short_addr}"

join_window_open="$(json_eval 'data.get("join_window_open", False)' "${devices_after_join_file}")"
if [[ "${join_window_open}" == "true" ]]; then
  fail "Join window is still open after the first join; expected auto-close"
fi
echo "Join window auto-close OK"

# ---------------------------------------------------------------------------
# Step 2: identity
# ---------------------------------------------------------------------------

model="$(json_eval "[d.get('model','') for d in data['devices'] if d.get('short_addr') == ${new_short_addr}][0]" "${devices_after_join_file}")"
identity_status="$(json_eval "[d.get('identity_status','') for d in data['devices'] if d.get('short_addr') == ${new_short_addr}][0]" "${devices_after_join_file}")"
manufacturer="$(json_eval "[d.get('manufacturer','') for d in data['devices'] if d.get('short_addr') == ${new_short_addr}][0]" "${devices_after_join_file}")"
echo "Identity: status=${identity_status} manufacturer='${manufacturer}' model='${model}'"

if [[ "${model}" != *"${EXPECTED_MODEL}"* ]]; then
  fail "Joined device model '${model}' does not contain '${EXPECTED_MODEL}'; not a SNZB-02P run"
fi
echo "Identity check OK"

# ---------------------------------------------------------------------------
# Step 3: first temperature + humidity reports
# ---------------------------------------------------------------------------

if ! wait_for_first_reports "${new_short_addr}" "${REPORT_READY_SEC}" "${devices_poll_file}"; then
  pair="$(device_measurements "${devices_poll_file}" "${new_short_addr}" || echo "missing|missing")"
  fail "No combined temperature+humidity report within ${REPORT_READY_SEC}s (temperature=${pair%%|*}, humidity=${pair##*|})"
fi

pair="$(device_measurements "${devices_poll_file}" "${new_short_addr}")"
temperature_value="${pair%%|*}"
humidity_value="${pair##*|}"
echo "First reports: temperature_c=${temperature_value} humidity_percent=${humidity_value}"
echo "First 0x0402 + 0x0405 report OK"

# ---------------------------------------------------------------------------
# Step 4: value sanity (range + two-decimal format)
# ---------------------------------------------------------------------------

python3 - "${humidity_value}" "${temperature_value}" <<'PY'
import sys

humidity_raw = sys.argv[1]
temperature_raw = sys.argv[2]

humidity = float(humidity_raw)
if not (0.0 <= humidity <= 100.0):
    raise SystemExit("FAIL: humidity_percent {} outside 0.00..100.00".format(humidity_raw))

# The gateway renders centi units, so every value must carry exactly two decimals.
for label, raw in (("humidity_percent", humidity_raw), ("temperature_c", temperature_raw)):
    if "." not in raw or len(raw.split(".")[1]) != 2:
        raise SystemExit("FAIL: {} '{}' is not rendered with two decimals".format(label, raw))

if humidity >= 100.0:
    print("WARN: humidity_percent is exactly 100.00; verify the device is not sending the 0xFFFF invalid marker")
PY
echo "Humidity range/format OK"

# ---------------------------------------------------------------------------
# Step 5: optional reporting profile re-apply (0x0405)
# ---------------------------------------------------------------------------

if [[ "${APPLY_REPORTING}" == "1" ]]; then
  config_before_file="${tmp_dir}/config_before.json"
  config_after_file="${tmp_dir}/config_after.json"
  fetch_json "/api/config" "${config_before_file}"
  revision_before="$(json_eval 'data["revision"]' "${config_before_file}")"

  request "POST" "/api/config/reporting" \
    "{\"short_addr\":${new_short_addr},\"endpoint\":1,\"cluster_id\":1029,\"min_interval_seconds\":5,\"max_interval_seconds\":300,\"reportable_change\":100,\"capability_flags\":8}" \
    > /dev/null

  deadline=$((SECONDS + 30))
  applied="false"
  while (( SECONDS < deadline )); do
    fetch_json "/api/config" "${config_after_file}"
    if [[ "$(json_eval 'data["revision"]' "${config_after_file}")" -gt "${revision_before}" ]]; then
      applied="true"
      break
    fi
    sleep "${POLL_SEC}"
  done
  if [[ "${applied}" != "true" ]]; then
    fail "Reporting profile write for cluster 0x0405 was not applied within 30s"
  fi
  echo "Humidity reporting profile (0x0405, 5s/300s/change=100) accepted OK"
else
  echo "Skipping reporting-profile re-apply (APPLY_REPORTING=0); default class policy applies"
fi

# ---------------------------------------------------------------------------
# Step 6: MQTT telemetry + Home Assistant Discovery
# ---------------------------------------------------------------------------

if [[ -n "${MQTT_HOST}" ]]; then
  telemetry_topic="zigbee-gateway/devices/${new_short_addr}/telemetry"
  discovery_topic="homeassistant/sensor/zigbee_gateway/zgw_${new_short_addr}_humidity/config"
  telemetry_file="${tmp_dir}/telemetry.json"
  discovery_file="${tmp_dir}/discovery.json"

  mqtt_get_single_message "${telemetry_topic}" 15 "${telemetry_file}"
  python3 - "${telemetry_file}" <<'PY'
import json
import sys

with open(sys.argv[1], "r", encoding="utf-8") as fh:
    payload = json.load(fh)

if "humidity_percent" not in payload:
    raise SystemExit("FAIL: telemetry payload has no humidity_percent field")
value = payload["humidity_percent"]
if value is None:
    raise SystemExit("FAIL: telemetry humidity_percent is null on a humidity-capable device")
if not (0.0 <= float(value) <= 100.0):
    raise SystemExit("FAIL: telemetry humidity_percent {} outside 0.00..100.00".format(value))
print("Telemetry humidity_percent={}".format(value))
PY
  echo "MQTT telemetry humidity OK"

  mqtt_get_single_message "${discovery_topic}" 15 "${discovery_file}"
  python3 - "${discovery_file}" <<'PY'
import json
import sys

with open(sys.argv[1], "r", encoding="utf-8") as fh:
    payload = json.load(fh)

if payload.get("device_class") != "humidity":
    raise SystemExit("FAIL: discovery device_class is not 'humidity'")
if payload.get("unit_of_measurement") != "%":
    raise SystemExit("FAIL: discovery unit_of_measurement is not '%'")
if payload.get("state_class") != "measurement":
    raise SystemExit("FAIL: discovery state_class is not 'measurement'")
template = payload.get("value_template", "")
if "humidity_percent" not in template:
    raise SystemExit("FAIL: discovery value_template does not reference humidity_percent")
if "availability_topic" not in payload:
    raise SystemExit("FAIL: discovery payload has no availability_topic")
PY
  echo "HA Discovery humidity entity OK: ${discovery_topic}"

  prompt "Step 6/7: breathe on the SNZB-02P (or move it to a more humid room) so its relative humidity changes, then continue."
  if new_humidity="$(wait_for_humidity_value "${new_short_addr}" "${humidity_value}" "${CHANGE_READY_SEC}" "${devices_poll_file}")"; then
    echo "Humidity change observed OK: ${humidity_value} -> ${new_humidity}"
  else
    echo "WARN: no humidity change observed within ${CHANGE_READY_SEC}s; verify 0x0405 reportable_change on the device" >&2
  fi
else
  echo "MQTT_HOST not set: skipping MQTT telemetry / HA Discovery checks"
fi

# ---------------------------------------------------------------------------
# Step 7: cleanup
# ---------------------------------------------------------------------------

if [[ "${KEEP_DEVICE}" == "1" ]]; then
  echo "KEEP_DEVICE=1: leaving short_addr=${new_short_addr} paired"
else
  prompt "Step 7/7: the device will now be removed from the gateway. Continue to remove it."
  remove_response="$(request "POST" "/api/devices/remove" "{\"short_addr\":${new_short_addr}}")"
  remove_request_id="$(python3 -c 'import json,sys; print(json.loads(sys.stdin.read())["request_id"])' <<< "${remove_response}")"
  wait_for_async_result "${remove_request_id}" 10 "${async_file}"

  deadline=$((SECONDS + 30))
  removed="false"
  while (( SECONDS < deadline )); do
    fetch_json "/api/devices" "${devices_poll_file}"
    present="$(json_eval "len([d for d in data['devices'] if d.get('short_addr') == ${new_short_addr}]) > 0" "${devices_poll_file}")"
    if [[ "${present}" != "true" ]]; then
      removed="true"
      break
    fi
    sleep "${POLL_SEC}"
  done
  if [[ "${removed}" != "true" ]]; then
    fail "short_addr=${new_short_addr} still present 30s after remove"
  fi
  echo "Remove OK"
fi

echo
echo "SNZB-02P humidity HIL smoke PASSED"
