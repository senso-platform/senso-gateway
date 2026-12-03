# Аутентификация устройств на Mosquitto 2.x

## Что реализовано

Рядом с IoT-ID Service собирается плагин **`iotid-mosquitto-auth.so`** для готового MQTT-брокера Eclipse Mosquitto. Мы не пишем свой MQTT-брокер.

Действия плагина:

- **CONNECT датчика:** `username=iot_id`, `password=access_key`, `client_id=device-{iot_id}`. Плагин вызывает `POST /api/v1/internal/mqtt/authenticate` с Bearer `IOTID_MQTT_HOOK_TOKEN`. Разрешаются только зарегистрированные ACTIVE-устройства с корректным ключом и `protocol=mqtt`.
- **Каждый PUBLISH датчика:** передаёт `iot_id` и топик в `/api/v1/internal/mqtt/authorize`. Допускает только `devices/{iot_id}/telemetry`, **QoS 1**, `retain=false`, устройство ACTIVE. Вызов производится при **каждой** публикации, поэтому SUSPEND/BLOCK/DELETE запрещают дальнейшую публикацию уже подключённого устройства. Само соединение при этом не обязательно немедленно закрывается.
- **Сервис-пересыльщик IoT-ID:** отдельные имя, пароль и MQTT client-id, имеет право подписываться на `devices/+/telemetry` и публиковать `gateway/input/{uuid}` с QoS 1. Не может читать чужие топики.
- **Тестовый получатель данных (роль `gateway-test`):** отдельные имя, пароль и MQTT client-id, может только подписаться на `gateway/input/+` и получать сообщения. **Это демонстрационная роль**, которую нужно пересмотреть после согласования интерфейса с командой шлюза.
- **Все остальные операции запрещены**; любой сбой API или некорректный ответ означает отказ (fail closed). Устройства не имеют права читать данные или публиковать непосредственно в топик шлюза.

Конкретные выходные MQTT-топики пока **предварительные**, до согласования с командой безопасного шлюза.

## 1. Зависимости и сборка (Ubuntu 22.04/24.04)

```bash
sudo apt update
sudo apt install mosquitto mosquitto-clients mosquitto-dev \
    libmosquitto-dev libcurl4-openssl-dev libjson-c-dev
cmake -S . -B build-mqtt -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
cmake --build build-mqtt -j2
ctest --test-dir build-mqtt --output-on-failure
```

CMake должен написать `Mosquitto IoT-ID authentication plugin enabled`. Должен появиться файл `build-mqtt/iotid-mosquitto-auth.so`. **Пакет `mosquitto-dev` нужен отдельно от `libmosquitto-dev`**, так как предоставляет заголовки брокерного плагина.

Новый тест `mqtt_broker_auth_integration` использует **реальный** Mosquitto с временными конфигурацией и SQLite-базой, запускает оба процесса и проверяет CONNECT, ACL, блокировку и возобновление. Другой тест (`mqtt_transport_integration`) остаётся отдельной проверкой пересылки на временном анонимном *локальном* брокере. Без установленного `mosquitto-dev` новый тест не будет добавлен в CTest — убедись, что CMake действительно нашёл плагин, а `ctest -N` перечисляет **пять** тестов.

## 2. Запуск локальной демонстрации

Существующий `config/mqtt.example.json` предназначен для TLS-подключения к внешнему брокеру. Для **локальной** проверки на `127.0.0.1` создай **свой файл** (например, `/tmp/iot-id-local.json`) на его основе с параметрами:

```json
"mqtt": {
  "enabled": true, "host": "127.0.0.1", "port": 18883,
  "tls": false, "client_id": "iot-id-relay", "forward_prefix": "gateway/input"
}
```

В этом JSON также должны остаться прежние поля `host`, `port`, `database`, `default_owner`. Для чистой демонстрации используй отдельную временную SQLite-базу и убедись, что HTTP-сервис слушает `127.0.0.1:8080`. **Не используй свою рабочую базу для экспериментов с удалением/блокировкой.**

Перед запуском в терминале, где будет Mosquitto, задай секреты (пример ниже генерирует новые для отдельного испытания; не добавляй их в Git):

```bash
export IOTID_MQTT_HOOK_TOKEN="$(openssl rand -hex 32)"
export IOTID_MQTT_PASSWORD="$(openssl rand -hex 32)"
export IOTID_BROKER_RELAY_PASSWORD="$IOTID_MQTT_PASSWORD"
export IOTID_BROKER_GATEWAY_PASSWORD="$(openssl rand -hex 32)"
export IOTID_MQTT_USERNAME=iot-id-relay
export IOTID_REGISTRATION_TOKEN="$(openssl rand -hex 32)"
export IOTID_ADMIN_TOKEN="$(openssl rand -hex 32)"
```

Данные переменные должны совпадать **между терминалом IoT-ID и терминалом Mosquitto** (например, передать их через закрытый локальный env-файл с правами `chmod 600` и `source` в обоих терминалах). Не хранить в репозитории. Подключения IoT-ID к брокеру и его серверные HTTP-хуки используют отдельные учётные данные.

Скопируй `config/mosquitto-auth.local.conf.example` во временный файл, укажи реальный **абсолютный путь** к `.so`, затем запусти:

```bash
mosquitto -c /tmp/iotid-mosquitto.conf -v
```

В другом терминале (с теми же переменными окружения):

```bash
./build-mqtt/iot-id-service --config /tmp/iot-id-local.json
```

На этой локальной проверке HTTP и MQTT **без TLS**, поэтому всё ограничено `127.0.0.1`. На реальной сети использовать только TLS и проверенные сертификаты.

### Пример полного сценария

Зарегистрируй устройство, сохрани `iot_id` и `access_key` из ответа HTTP 201. Далее:

```bash
# Терминал A: подписка от имени тестового получателя
mosquitto_sub -h 127.0.0.1 -p 18883 \
  -u gateway-test -P "$IOTID_BROKER_GATEWAY_PASSWORD" -i gateway-test \
  -t 'gateway/input/+'

# Терминал B: публикация от имени зарегистрированного устройства
mosquitto_pub -h 127.0.0.1 -p 18883 \
  -u "$IOT_ID" -P "$ACCESS_KEY" -i "device-$IOT_ID" \
  -q 1 -t "devices/$IOT_ID/telemetry" -m '{"temperature":23.5}'
```

`IOT_ID` и `ACCESS_KEY` — значения реального HTTP-ответа. Для проверки запрещённого перехода выполни `POST /api/v1/admin/devices/{iot_id}/suspend` с административным Bearer, затем повтори публикацию. Сообщение не должно попадать получателю. После `resume` снова должно проходить.

## 3. Внешняя сеть и эксплуатация

Для реального подключения устройств нельзя оставлять локальную конфигурацию. Требуется настроить **MQTT/TLS**, сертификат брокера и проверку доверия в IoT-ID (`mqtt.tls=true`, `mqtt.ca_file`), ограничить сеть доступа к `/api/v1/internal/mqtt/*` и защитить подключение плагина к IoT-ID (loopback или HTTPS с CA). Плагин поддерживает `plugin_opt_api_base https://...` и опциональный `plugin_opt_api_ca_file /.../ca.crt`; проверку TLS-сертификата не отключает. Загружать плагин только в контролируемый listener, не комбинировать его с другими ACL/password_file, способными обойти ограничения.

**Ограничения реализации:** HTTP-проверка выполняется синхронно из callback брокера с таймаутом 1.5 секунды; для высоконагруженного промышленного брокера потребуется оценить задержки и, при необходимости, использовать асинхронный интерфейс. Плагин не завершает уже открытое MQTT-соединение при блокировке, но запрещает новые PUBLISH, проверяя ACTIVE на каждое сообщение. Уже принятые/отправленные ранее пакеты не могут быть «отозваны». Права получателя и топики необходимо согласовать с командой безопасного шлюза. Не заявляется сквозная гарантия exactly-once.
