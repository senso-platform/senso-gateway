> Исторический документ этапов 2–5. Команды, пути и промежуточные ограничения ниже не являются актуальной инструкцией объединённого репозитория; см. корневой README и docs/deployment.md.

# Senso Gateway — этап 3: постоянная очередь и MQTT-отправитель

Адаптер C++17 использует существующий `ids-core`, подключается к локальному IoT-ID REST и Mosquitto. Добавлена опциональная постоянная очередь SQLite и отдельный MQTT-отправитель платформы; stdout JSONL сохраняется для диагностики и тестов. Не перезаписывает существующие репозитории IoT-ID и IDS. Нужен IDS с `ids-platform-contracts.patch`.

## Сборка и тестирование на Ubuntu

```bash
sudo apt install build-essential cmake pkg-config libjson-c-dev libssl-dev libcurl4-openssl-dev libmosquitto-dev libsqlite3-dev mosquitto mosquitto-clients python3-venv clang-format
python3 -m venv .venv
source .venv/bin/activate
python -m pip install -r requirements.txt
cmake -S . -B build -DIDS_SOURCE_DIR="$HOME/IDS/ids-poc" \
  -DPython3_EXECUTABLE="$PWD/.venv/bin/python3" \
  -DPLATFORM_CONTRACTS_DIR="$HOME/senso-contracts" \
  -DIOTID_EXECUTABLE="$HOME/Registration/iot-id-service/build-mqtt/iot-id-service" \
  -DSENSO_ENABLE_MQTT=ON -DBUILD_TESTING=ON
cmake --build build -j2
ctest --test-dir build --output-on-failure
```

Заменить `IDS_SOURCE_DIR` фактическим путем к каталогу IDS. Схемы проверяются по переданному checkout contracts, ранее использованная ревизия: `6269c2417203b7cbb1c3f1ce740ae256242797b5`. Без внешних схем используется локальная схема IDS; это не подтверждает совместимость с backend. MQTT включен по умолчанию и требует libmosquitto; `-DSENSO_ENABLE_MQTT=OFF` только для тестирования без брокера.

Автоматический MQTT smoke test (отдельные временные порты, SQLite, случайные секреты; существующие службы не затрагиваются):

```bash
python3 tests/mqtt_smoke.py \
  "$HOME/Registration/iot-id-service/build-mqtt/iot-id-service" \
  "$HOME/Registration/iot-id-service/build-mqtt/iotid-mosquitto-auth.so" \
  build/senso-gateway config/profiles.json
```

Перед коммитом: `bash scripts/format-cpp.sh --apply`, `bash scripts/format-cpp.sh --check`, повторная сборка и CTest.

## Запуск с работающими IoT-ID и Mosquitto

В окружении нужны действующие `IOTID_ADMIN_TOKEN` и `IOTID_BROKER_GATEWAY_PASSWORD`. Использовать локальную конфигурацию из IoT-ID; не записывать секреты в Git. Порт брокера по умолчанию 18883, API 8080, username/client ID `gateway-test` (существующая ограниченная роль). Если запущен тестовый mosquitto_sub с тем же client ID, остановить его перед запуском. Параметры роли можно переопределить через `SENSO_LOCAL_MQTT_USERNAME`, `SENSO_LOCAL_MQTT_CLIENT_ID`, но они должны соответствовать конфигурации плагина.

```bash
export SENSO_LOCAL_MQTT_PORT=18883
./build/senso-gateway --mqtt config/profiles.json http://127.0.0.1:8080 > messages.jsonl
```

В режиме `--live-jsonl` вход имеет формат `{"topic":"gateway/input/<uuid>","payload":{"temperature":23.5}}` и передается через stdin. Старый режим `senso-gateway profiles.json registry.json` сохраняется для офлайн-тестов. При живой проверке перед каждой телеметрией вызывается GET `/api/v1/admin/devices/{iot_id}`; ошибка HTTP, некорректный ответ или состояние не ACTIVE отклоняют измерение. Каждому профилю соответствует независимый IDS runtime; новый UUID не сбрасывает предыдущую историю. Новые устройства с известным device_uid из profiles.json обнаруживаются при первом валидном измерении. Профили неизвестных UID не создаются автоматически. В живом MQTT-режиме раз в пять секунд проверяются уже известные устройства и вызывается IDS tick. Порог потери определяется IDS. В offline/live-jsonl режиме для проверки таймера используется `{"tick":true}`.

## Ограничения этапа

* Реестр и MQTT используют только loopback. Для запроса реестра временно используется существующий административный токен; до production нужен отдельный read-only service token/интерфейс и TLS. HTTP проверяется синхронно: тесты не доказывают достаточную производительность, опрос известных датчиков занимает время. Изменение состояния между REST-проверками и брокерными операциями не атомарно.
* MQTT subscriber использует clean session, не гарантирует доставку во время отключения. Без SENSO_OUTBOX_DB выход только stdout. С очередью есть исходящая публикация, но пока нет LWT, DEVICE_INVENTORY или GATEWAY_STATUS. Таймер потери работает только для уже известных датчиков и может сработать после сетевого простоя. Аномальные числовые показания пока передаются вместе с событием, не блокируются автоматически.
* `gatewayId` из примера — тестовый, нужен настоящий ID платформы. `DEVICE_DISCOVERED` формируется при первом принятом измерении, не при самой регистрации. Схемы и реальные правила backend требуется проверить с клонированным contracts.
* Этап 2: пользователь подтвердил CTest 6/6 и живой MQTT smoke test. Этап 3: локальная сборка без libmosquitto, CTest 8/8 с локальными схемами и живым HTTP IoT-ID. Новый MQTT-отправитель ещё не собран и не проверен с настоящим брокером в среде подготовки. Внешние схемы и clang-format здесь недоступны.



## Этап 3: проверка исходящей очереди

```bash
python3 tests/platform_mqtt_smoke.py build/senso-gateway build/senso-platform-sender config/profiles.json
```

Сценарий использует временную БД, отдельный локальный брокер и случайный тестовый пароль. Проверяет сохранение очереди при недоступности брокера, перезапуск отправителя, точное совпадение исходных сообщений и удаление после PUBACK. Это не тест Java backend.

## Подключение к брокеру платформы

Создать закрытый каталог данных (`umask 077; mkdir -p data; chmod 700 data`). Установить одинаковый абсолютный `SENSO_OUTBOX_DB` для шлюза и отправителя. `SENSO_PLATFORM_GATEWAY_ID` должен совпадать с gatewayId в profiles.json. Логин брокера — gatewayId; пароль выдаёт администратор платформы. Не сохранять пароль в Git; экспортировать из закрытого файла окружения или вводить через `read -rs`.

```bash
export SENSO_OUTBOX_DB="$PWD/data/platform-outbox.db"
export SENSO_PLATFORM_GATEWAY_ID=gw-lab-main  # заменить на выданный платформой ID
export SENSO_PLATFORM_MQTT_HOST=127.0.0.1  # заменить на реальный адрес
export SENSO_PLATFORM_MQTT_PORT=1883
read -rs -p 'MQTT password: ' SENSO_PLATFORM_MQTT_PASSWORD; echo
export SENSO_PLATFORM_MQTT_PASSWORD
./build/senso-platform-sender
```

Для внешнего подключения установить `SENSO_PLATFORM_MQTT_CA=/path/to/ca.pem`, порт 8883, DNS-имя брокера. Проверка сертификата и имени обязательна; plaintext разрешён только 127.0.0.1. Отдельно запустить gateway с тем же outbox DB и локальными учётными данными IoT-ID. Один экземпляр отправителя на БД. Очередь FIFO до 10000 записей; при переполнении/ошибке SQLite шлюз завершится с ошибкой. Не удалять БД до подтверждения доставки. Повторно отправляется сохранённый payload без смены messageId. PUBACK подтверждает брокер, не обработку backend. Авария между PUBACK и удалением допускает повтор. При локальном входящем MQTT clean session и при ошибке записи возможна потеря входного пакета, то есть сквозной гарантии доставки пока нет. События одного измерения записываются отдельными транзакциями, не атомарным пакетом. При блокировке устройства уже сформированные исторические сообщения сохраняются в очереди; это не отзыв ранее принятых данных. Не менять gatewayId для непустой очереди. Статус/LWT и инвентаризация — отдельный этап. В закреплённом OpenAPI отсутствует создание шлюза, поэтому не реализован выдуманный endpoint.

## Stage 4: retained gateway lifecycle status

The MQTT adapter writes its current `gatewayId`, `bootId`, UTC heartbeat and
local MQTT subscription readiness into the existing platform outbox database.
The platform sender waits for a fresh ready heartbeat before connecting,
uses the same `bootId` in its retained status and Last Will, and reconnects
when the adapter starts a new boot. Both processes must share the same
`SENSO_OUTBOX_DB` (one writer and one sender per gateway).

Status topic: `senso/v1/gw/{gatewayId}/status`, QoS 1, retained.
`ONLINE` means the adapter is reporting a fresh local MQTT subscription;
`DEGRADED` means that readiness was lost or the last heartbeat is more than
15 seconds old. It does not certify every dependency or sensor. The sender
publishes status on transition and every 30 seconds; on an unexpected sender
exit the broker publishes the registered `OFFLINE` Will. On a graceful exit
the sender attempts a retained `OFFLINE` with PUBACK. Status is not stored in
the durable telemetry/events queue (stale status must not be replayed).

`SENSO_ENABLE_STATUS=1` is the default. For the isolated Stage 3 sender smoke
or deliberate draining without a live adapter, set `SENSO_ENABLE_STATUS=0`.
The old smoke script sets that explicitly. If a disconnected sender cannot
obtain a fresh heartbeat in status mode, it waits rather than claims ONLINE.
Heartbeat timestamps use UTC on the same host; a large clock change can
cause a conservative degraded/waiting state. Optional status payload fields
are omitted rather than guessed. The runtime process heartbeat is not a
replacement for an accurate per-device connection inventory. In particular,
IoT-ID `ACTIVE` does not mean physically connected; `DEVICE_INVENTORY` is
not implemented here until the broker exposes authoritative connection state.

Run the original local MQTT smoke plus the new platform status test:

```bash
python3 tests/mqtt_smoke.py \
  "$HOME/Registration/iot-id-service/build-mqtt/iot-id-service" \
  "$HOME/Registration/iot-id-service/build-mqtt/iotid-mosquitto-auth.so" \
  build/senso-gateway config/profiles.json \
  build/senso-platform-sender "$HOME/senso-contracts"
```

This test starts two temporary authenticated brokers and temporary databases;
it verifies status from new subscribers, boot change, forced termination
(Last Will) and graceful stop. CTest includes `gateway_status_contract`.

## Stage 5 — DEVICE_INVENTORY

Update **only** `iot-id-service/src/mosquitto/IotIdAuthPlugin.cpp` with the
file in `iot-id-update/` (original from the supplied Registration.zip;
prior integration-prep patch did not modify this file). Back up the existing
file and check diff, run its formatter, rebuild and rerun all five IoT-ID
CTest tests. Restart the broker to load the new plugin. The old plugin does
not allow the new presence subscription.

The local plugin tracks successful device BASIC_AUTH callbacks and removes
connection objects at DISCONNECT (including old duplicate connections).
Every five seconds it publishes a non-retained, QoS 1 snapshot on the
reserved `gateway/internal/presence` topic. Only the gateway reader can
subscribe/read; devices and relay cannot publish there. No credentials are
included. Mosquitto 2.0 lacks a separate post-CONNACK connect event, so
successful authentication is the PoC approximation of session admission;
rare failure after authentication is a limitation to verify with the
actual broker. Broker keepalive determines detection time of silent links.

The gateway requires successful subscriptions and fresh, valid presence
snapshots for ONLINE. It reads registry state for every reported ID, includes
only authorized ACTIVE MQTT devices, and preserves connected devices without
an IDS profile (capabilities optional). This is an authorized-session
inventory, not an inventory of all registered devices. Empty snapshots are
valid. If a nonempty snapshot cannot be fully resolved, a duplicate ID is
present, or >100 distinct sessions are reported, it rejects the whole
snapshot rather than falsely reporting absent devices. Emits full inventory
at first snapshot, on change, and every 60 s while valid; all go through
the existing durable outbox on `senso/v1/gw/{gatewayId}/events`, QoS 1,
non-retained. The current per-device HTTP lookup is sequential; high-load
performance and snapshots spanning concurrent state changes remain PoC
limitations. Internal snapshot handling can be tested using `--live-jsonl`
without MQTT; this input mode is a trusted test interface, not a network API.

`tests/inventory.py` exercises a real registry, validates the optional external
schema, and checks outbox records. The extended `tests/mqtt_smoke.py` also
holds a real MQTT connection with no telemetry, checks block/unblock and both
normal and unexpected disconnects; use the updated plugin and run as for
stage 4. Local MQTT client and plugin require real Mosquitto headers/libraries
for build and smoke verification. Inventory does not perform backend onboarding.
