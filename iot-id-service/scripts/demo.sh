#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
: "${IOTID_REGISTRATION_TOKEN:?Сначала загрузите .env}"
: "${IOTID_ADMIN_TOKEN:?Сначала загрузите .env}"
BASE="${IOTID_URL:-http://127.0.0.1:8080}"
CURL_OPTS=()
if [[ "${BASE}" == https:* ]]; then CURL_OPTS+=(--cacert "config/server.crt"); fi
DEMO_UID="demo-$(openssl rand -hex 5)"
ADMIN=(-H "Authorization: Bearer ${IOTID_ADMIN_TOKEN}")
json() { jq -n --arg uid "$DEMO_UID" --arg reg "$IOTID_REGISTRATION_TOKEN" '{device_uid:$uid,type:"temperature_sensor",protocol:"mqtt",token:$reg}'; }
change() {
  local method="$1" suffix="$2" reason="$3"
  curl -fsS "${CURL_OPTS[@]}" -X "$method" "$BASE/api/v1/admin/devices/$ID$suffix" \
    "${ADMIN[@]}" -H 'Content-Type: application/json' --data "$(jq -n --arg reason "$reason" '{reason:$reason}')" | jq .
}
echo "[1] Регистрация $DEMO_UID"
REG=$(json | curl -fsS "${CURL_OPTS[@]}" -X POST "$BASE/api/v1/devices/register" -H 'Content-Type: application/json' --data-binary @-)
ID=$(jq -r '.iot_id' <<< "$REG")
# Never print the access_key in automated demos.
jq 'del(.access_key)' <<< "$REG"
echo "[2] Повторная регистрация (ожидается 409)"
CODE=$(json | curl -sS "${CURL_OPTS[@]}" -o /dev/null -w '%{http_code}' -X POST "$BASE/api/v1/devices/register" -H 'Content-Type: application/json' --data-binary @-)
[[ "$CODE" == 409 ]] || { echo "Ожидался 409, получен $CODE" >&2; exit 1; }
echo '409 Conflict — правильно'
echo "[3] ACTIVE → SUSPENDED → ACTIVE"
change POST /suspend 'Scheduled maintenance'
change POST /resume 'Maintenance completed'
echo "[4] ACTIVE → BLOCKED → ACTIVE"
change POST /block 'Suspected compromise'
change POST /unblock 'Admin verified device'
echo "[5] ACTIVE → DELETED"
change DELETE '' 'Device decommissioned'
echo "[6] Попытка активации DELETED (ожидается 409)"
CODE=$(curl -sS "${CURL_OPTS[@]}" -o /dev/null -w '%{http_code}' -X POST \
  "$BASE/api/v1/admin/devices/$ID/resume" "${ADMIN[@]}" \
  -H 'Content-Type: application/json' -d '{"reason":"Should fail"}')
[[ "$CODE" == 409 ]] || { echo "Ожидался 409, получен $CODE" >&2;exit 1;}
echo '409 Conflict — правильно'
echo "[7] Итоговая запись"
curl -fsS "${CURL_OPTS[@]}" "$BASE/api/v1/admin/devices/$ID" "${ADMIN[@]}" | jq .
echo "[8] Последние события"
curl -fsS "${CURL_OPTS[@]}" "$BASE/api/v1/admin/events?iot_id=$ID" "${ADMIN[@]}" | jq .
echo "Готово. Для проверки перезапуска перезапустите сервис и снова запросите /api/v1/admin/devices/$ID"
