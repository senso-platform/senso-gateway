#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.."
root="$PWD"
plugin="$root/build/iot-id-service/iotid-mosquitto-auth.so"
[[ -f "$plugin" ]] || { echo 'Build full MQTT project first.' >&2; exit 1; }
umask 077
mkdir -p data
chmod 700 data
if [[ ! -e data/local.env ]]; then
  relay=$(openssl rand -hex 32)
  {
    printf 'export IOTID_REGISTRATION_TOKEN=%s\n' "$(openssl rand -hex 32)"
    printf 'export IOTID_ADMIN_TOKEN=%s\n' "$(openssl rand -hex 32)"
    printf 'export IOTID_MQTT_HOOK_TOKEN=%s\n' "$(openssl rand -hex 32)"
    printf 'export IOTID_MQTT_USERNAME=iot-id-relay\n'
    printf 'export IOTID_MQTT_PASSWORD=%s\n' "$relay"
    printf 'export IOTID_BROKER_RELAY_PASSWORD=%s\n' "$relay"
    printf 'export IOTID_BROKER_GATEWAY_PASSWORD=%s\n' "$(openssl rand -hex 32)"
    printf 'export SENSO_LOCAL_MQTT_PORT=18883\n'
    printf 'export SENSO_OUTBOX_DB=%q\n' "$root/data/platform-outbox.db"
  } > data/local.env
fi
chmod 600 data/local.env
sed "s|@PLUGIN@|$plugin|g" deploy/mosquitto.local.conf.in > data/mosquitto.conf
printf 'Local config prepared. See docs/deployment.md.\n'
