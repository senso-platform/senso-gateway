#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ -e config/server.key || -e config/server.crt ]]; then
  echo "Сертификат или ключ уже существует; не перезаписываем." >&2
  exit 1
fi
umask 077
openssl req -x509 -newkey rsa:3072 -sha256 -nodes -days 7 \
  -keyout config/server.key -out config/server.crt -subj '/CN=localhost' \
  -addext 'subjectAltName=DNS:localhost,IP:127.0.0.1'
chmod 600 config/server.key
echo "Сгенерирован тестовый TLS-сертификат на 7 дней."
echo "В curl используйте --cacert config/server.crt (только для локального теста)."
