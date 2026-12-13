#!/usr/bin/env bash
# Local integration demonstration against an already-running Senso backend.
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
root=$PWD
umask 077
export NO_PROXY="127.0.0.1,localhost${NO_PROXY:+,$NO_PROXY}"
export no_proxy="$NO_PROXY"

for tool in curl jq mosquitto mosquitto_pub openssl; do
  command -v "$tool" >/dev/null || { echo "Missing command: $tool" >&2; exit 1; }
done
for binary in build/iot-id-service/iot-id-service build/gateway/senso-gateway build/gateway/senso-platform-sender; do
  [[ -x "$binary" ]] || { echo "Build the full project first: $binary" >&2; exit 1; }
done
http() { curl --noproxy '*' --connect-timeout 2 --max-time 5 -fsS "$@"; }
for port in 8080 8082; do
  http "http://127.0.0.1:$port/actuator/health" | jq -e '.status == "UP"' >/dev/null || {
    echo "Backend not ready on port $port" >&2; exit 1;
  }
done
for port in 8081 18883; do
  if (echo >/dev/tcp/127.0.0.1/"$port") 2>/dev/null; then
    echo "Port $port is occupied. Stop the previous local gateway processes first." >&2
    exit 1
  fi
done
export SENSO_PLATFORM_GATEWAY_ID=gw-emulator-01
export SENSO_PLATFORM_MQTT_HOST=127.0.0.1
export SENSO_PLATFORM_MQTT_PORT="${SENSO_PLATFORM_MQTT_PORT:-1884}"
if [[ -z "${SENSO_PLATFORM_MQTT_PASSWORD:-}" ]]; then
  read -rsp 'Local RabbitMQ gateway password: ' SENSO_PLATFORM_MQTT_PASSWORD
  echo
fi
: "${SENSO_PLATFORM_MQTT_PASSWORD:?MQTT password required}"
export SENSO_PLATFORM_MQTT_PASSWORD
unset SENSO_PLATFORM_MQTT_CA
export SENSO_ENABLE_STATUS=1

bash scripts/init-local.sh
source data/local.env
work=$(mktemp -d "$root/data/demo.XXXXXXXX")
export SENSO_OUTBOX_DB="$work/outbox.db"
export SENSO_LOCAL_MQTT_PORT=18883
export SENSO_LOCAL_MQTT_CLIENT_ID=gateway-test
export SENSO_LOCAL_MQTT_USERNAME=gateway-test
jq --arg db "$work/devices.db" '.database = $db' config/iot-id.local.json > "$work/iot-id.json"
jq --arg gw "$SENSO_PLATFORM_GATEWAY_ID" '.gatewayId = $gw' config/profiles.json > "$work/profiles.json"

pids=()
cleanup() {
  local status=$? i pid
  trap - EXIT INT TERM
  for ((i=${#pids[@]}-1; i>=0; i--)); do
    pid=${pids[i]}
    kill -TERM "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
  done
  echo "Demo processes stopped. Logs and isolated databases: $work"
  exit "$status"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
start() {
  local log=$1; shift
  "$@" >"$work/$log" 2>&1 &
  pids+=("$!")
}
wait_until() {
  local label=$1; shift
  for ((attempt=0; attempt<40; attempt++)); do
    if "$@"; then return 0; fi
    for pid in "${pids[@]}"; do
      kill -0 "$pid" 2>/dev/null || { echo "Process exited: $pid (see $work)" >&2; return 1; }
    done
    sleep 1
  done
  echo "Timeout: $label (see $work)" >&2
  return 1
}
ready() { http http://127.0.0.1:8081/health/ready >/dev/null 2>&1; }
metrics() { http http://127.0.0.1:8082/actuator/prometheus; }
count() {
  awk -v t="$1" '/^ingest_messages_total\{/ && index($0,"result=\"accepted\"") && index($0,"type=\"" t "\"") {n+=$NF} END{printf "%.0f\n", n+0}' "$2"
}
message_types=(DEVICE_DISCOVERED DEVICE_INVENTORY GATEWAY_STATUS SECURITY_EVENT TELEMETRY)
metrics > "$work/before.prom"
start mosquitto.log mosquitto -c data/mosquitto.conf -v
start iot-id.log build/iot-id-service/iot-id-service --config "$work/iot-id.json"
wait_until 'IoT-ID ready' ready
start gateway.log build/gateway/senso-gateway --mqtt "$work/profiles.json" http://127.0.0.1:8081
wait_until 'gateway subscription' grep -q 'Subscribed:' "$work/gateway.log"
start sender.log build/gateway/senso-platform-sender
wait_until 'platform MQTT connection' grep -q 'Platform MQTT connected' "$work/sender.log"

echo 'Registering sensor-001 in a fresh demo database...'
result=$(http -X POST http://127.0.0.1:8081/api/v1/devices/register \
  -H 'Content-Type: application/json' --data "$(jq -n --arg token "$IOTID_REGISTRATION_TOKEN" \
  '{device_uid:"sensor-001",type:"temperature_sensor",protocol:"mqtt",token:$token}')")
iot_id=$(jq -er '.iot_id | select(type == "string" and length > 0)' <<< "$result")
access_key=$(jq -er '.access_key | select(type == "string" and length > 0)' <<< "$result")
unset result
printf 'Device ID: %s\n' "$iot_id"
# Keep a real MQTT session open long enough for the broker presence snapshot.
echo 'Publishing 23.5 and 130 degrees...'
{ printf '%s\n' '{"temperature":23.5}'; sleep 6; printf '%s\n' '{"temperature":130}'; sleep 10; } |
  mosquitto_pub -h 127.0.0.1 -p 18883 -u "$iot_id" -P "$access_key" \
    -i "device-$iot_id" -q 1 -t "devices/$iot_id/telemetry" -l
unset access_key
latest() {
  http "http://127.0.0.1:8080/api/v1/debug/devices/$SENSO_PLATFORM_GATEWAY_ID/$iot_id/latest" > "$work/latest.json" 2>/dev/null &&
    jq -e 'any(.[]; .metric == "temperature" and .value == 130)' "$work/latest.json" >/dev/null 2>&1
}
wait_until 'temperature 130 stored in backend' latest
jq . "$work/latest.json"
all_types() {
  metrics > "$work/after.prom" || return 1
  local type
  for type in "${message_types[@]}"; do
    (( $(count "$type" "$work/after.prom") > $(count "$type" "$work/before.prom") )) || return 1
  done
}
if ! wait_until 'all five message types accepted (check diagnostic queue bindings)' all_types; then
  grep '^ingest_messages_total{' "$work/after.prom" || true
  exit 1
fi
echo 'Accepted messages during this demo:'
for type in "${message_types[@]}"; do
  printf '%-20s +%d\n' "$type" "$(( $(count "$type" "$work/after.prom") - $(count "$type" "$work/before.prom") ))"
done
echo 'PASS: backend telemetry readback and acceptance of all five message types.'
echo 'Press Enter to stop only the four demo gateway processes.'
read -r _ || true
