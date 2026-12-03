#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ -e .env ]]; then
  echo ".env уже существует. Секреты не перезаписаны."
  exit 0
fi
umask 077
{
  printf 'IOTID_REGISTRATION_TOKEN=%s\n' "$(openssl rand -hex 32)"
  printf 'IOTID_ADMIN_TOKEN=%s\n' "$(openssl rand -hex 32)"
} > .env
chmod 600 .env
echo "Создан .env (права 600). Секреты не выводятся на экран."
echo "Загрузить переменные: set -a; source .env; set +a"
