# Запуск локального стенда и подключение backend

Все команды из корня репозитория после полной сборки. Виртуальное окружение и пути старых этапов не нужны при запуске бинарников. Этот стенд использует loopback, не предназначен для внешнего доступа. Для внешнего брокера обязателен TLS.

## 1. Подготовка локальных секретов

```bash
bash scripts/init-local.sh
```

Создаётся закрытый `data/local.env` со случайными регистрационным, административным и внутренним токенами, паролями relay и gateway reader. Существующий env не перезаписывается. Конфигурация Mosquitto генерируется с абсолютным путём к плагину. `data/` исключён из Git. Не запускайте брокер через sudo и не публикуйте содержимое env. Если репозиторий перемещён, обновите абсолютный `SENSO_OUTBOX_DB` в env, сохранив саму БД.

## 2. Запуск процессов

Терминал A — локальный брокер:

```bash
source data/local.env
mosquitto -c data/mosquitto.conf -v
```

Терминал B — IoT-ID:

```bash
source data/local.env
build/iot-id-service/iot-id-service --config config/iot-id.local.json
```

Проверка из другого терминала: `curl -fsS http://127.0.0.1:8081/health/ready`.

Терминал C — обработчик шлюза:

```bash
source data/local.env
build/gateway/senso-gateway --mqtt config/profiles.json http://127.0.0.1:8081
```

Профиль `sensor-001` соответствует тестовому датчику температуры. Для других устройств добавьте профили в config/profiles.json; для платформы замените gatewayId на выданный ID **до** начала формирования очереди. Не меняйте gatewayId непустой очереди. stdout — диагностические JSONL, не сохраняйте его в публичный Git.

## 3. Датчик и пробная публикация

Терминал D. В следующем примере нужен jq (`sudo apt install jq`). Регистрация одноразовая для device_uid; повтор возвращает 409. Ключ нельзя повторно получить из API.

```bash
source data/local.env
RESULT=$(curl -fsS -X POST http://127.0.0.1:8081/api/v1/devices/register \
  -H 'Content-Type: application/json' \
  --data "$(jq -n --arg token "$IOTID_REGISTRATION_TOKEN" \
    '{device_uid:"sensor-001",type:"temperature_sensor",protocol:"mqtt",token:$token}')")
IOT_ID=$(jq -r '.iot_id' <<< "$RESULT")
ACCESS_KEY=$(jq -r '.access_key' <<< "$RESULT")
mosquitto_pub -h 127.0.0.1 -p 18883 -u "$IOT_ID" -P "$ACCESS_KEY" \
  -i "device-$IOT_ID" -q 1 -t "devices/$IOT_ID/telemetry" -m '{"temperature":23.5}'
mosquitto_pub -h 127.0.0.1 -p 18883 -u "$IOT_ID" -P "$ACCESS_KEY" \
  -i "device-$IOT_ID" -q 1 -t "devices/$IOT_ID/telemetry" -m '{"temperature":130}'
```

На терминале C ожидаются DEVICE_DISCOVERED, TELEMETRY и SECURITY_EVENT для аномального значения. Поскольку `mosquitto_pub` сразу отключается, он может не появиться в периодическом inventory; автоматический MQTT-тест удерживает соединение. Для повторной регистрации на чистом стенде используйте отдельную временную БД или новый UID и соответствующий профиль, не удаляйте рабочую БД. Секреты примера используются только в локальном PoC; аргументы команд могут быть видны локальным пользователям.

## 4. Подключение внешнего брокера

Получить у команды платформы адрес, gatewayId, пароль MQTT и доверенный CA. Согласовать UUID и соответствие состояний, сверить ревизию контрактов. Backend не требуется для локальных тестов. Использовать отдельный порт RabbitMQ, если он развёрнут рядом с Mosquitto.

Терминал E (после установки правильного gatewayId в профиле):

```bash
source data/local.env
read -rp 'Gateway ID: ' SENSO_PLATFORM_GATEWAY_ID
read -rp 'Platform MQTT hostname: ' SENSO_PLATFORM_MQTT_HOST
read -rp 'CA file: ' SENSO_PLATFORM_MQTT_CA
read -rsp 'Platform MQTT password: ' SENSO_PLATFORM_MQTT_PASSWORD; echo
export SENSO_PLATFORM_GATEWAY_ID SENSO_PLATFORM_MQTT_HOST
export SENSO_PLATFORM_MQTT_CA SENSO_PLATFORM_MQTT_PASSWORD
export SENSO_PLATFORM_MQTT_PORT=8883
build/gateway/senso-platform-sender
```

Для изолированного тестового брокера на 127.0.0.1 допустим plaintext и соответствующий порт, но не удалённое plaintext-подключение. Sender ожидает готовый heartbeat и использует общую БД outbox. При остановке сначала отправитель, затем обработчик, IoT-ID и брокер; при штатном выходе sender пытается отправить OFFLINE с PUBACK. Для проверки очереди и статусов используйте CTest. PUBACK — подтверждение брокера, не запись в backend.
