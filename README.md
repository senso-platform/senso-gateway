# Senso Gateway

Безопасный шлюз IoT для [Senso Platform](https://github.com/senso-platform). Реализован на C++17 для Linux: регистрация устройств, аутентификация MQTT, приём телеметрии, обнаружение аномалий, преобразование сообщений по общим контрактам и доставка в MQTT-брокер платформы.

**Статус:** интегрированный PoC. До объединения репозитория пользователь подтвердил 5/5 тестов IoT-ID, 10/10 тестов IDS/адаптера и сквозные MQTT-проверки. Настоящий Java backend ещё не проверен. Не является готовым промышленным шлюзом.

## Архитектура

```mermaid
flowchart LR
    D[IoT-устройства] --> M[Mosquitto + auth/ACL]
    M <-->|HTTP hooks| I[IoT-ID Service]
    I --- DB[(SQLite: реестр и relay outbox)]
    I -->|relay publish| M
    M -->|gateway/input/+| G[Gateway adapter]
    M -->|presence| G
    G -->|REST: состояние| I
    G --> IDS[ids-core]
    IDS --> G
    G --> Q[(SQLite: platform outbox / heartbeat)]
    Q --> S[Platform sender]
    S -->|MQTT QoS 1| B[Брокер платформы / RabbitMQ]
    B --> BE[Senso Backend]
```

| Каталог | Содержание |
|---|---|
| `iot-id-service/` | Реестр, REST, SQLite, MQTT relay и плагин Mosquitto |
| `ids/` | Правила детектирования, библиотека ids-core, автономный CLI |
| `gateway/` | Нормализация, инвентаризация, очередь, отправитель и сквозные тесты |
| `contracts/` | Общие схемы, Git submodule (инициализируется после распаковки) |
| `config/` | Пример профилей датчиков и конфигурация локального стенда |
| `deploy/` | Локальные шаблоны развёртывания |
| `scripts/` | Инициализация контрактов, окружения и форматирование |
| `docs/` | Архитектура, запуск, проверка, ограничения и история |

## Сборка и тестирование

Ubuntu 24.04; CMake ≥ 3.16, компилятор с C++17, Mosquitto ≥ 2.0, Python 3.

```bash
sudo apt update
sudo apt install build-essential cmake pkg-config git libboost-dev \
  libsqlite3-dev libssl-dev libjson-c-dev libcurl4-openssl-dev \
  mosquitto mosquitto-clients mosquitto-dev libmosquitto-dev \
  python3-venv openssl curl jq clang-format-18
```

Для архива исходников (однократно, до первого коммита):

```bash
git init -b main
bash scripts/init-contracts.sh
```

Если контракты уже клонированы локально, вместо последней команды можно использовать `bash scripts/init-contracts.sh "$HOME/senso-contracts"`. Скрипт создаёт отдельную копию и фиксирует проверенную ревизию, не меняя оригинал. Для обычного клона Git-репозитория: `git submodule update --init --recursive`.

```bash
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements.txt

bash scripts/format-cpp.sh --apply
bash scripts/format-cpp.sh --check
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug \
  -DPython3_EXECUTABLE="$PWD/.venv/bin/python3"
cmake --build build -j2
ctest --test-dir build --output-on-failure
```

Ожидается 17 тестов: 5 IoT-ID, 4 IDS, 6 gateway, 2 сквозных MQTT. Скрипты запускают временные локальные брокеры и временные базы, не затрагивая рабочие данные. Проверка не требует запущенного backend. MQTT и оригинальные контракты обязательны по умолчанию. Не выключайте их для проверки перед публикацией. Для диагностики без этих зависимостей доступны `-DSENSO_ENABLE_MQTT=OFF -DSENSO_REQUIRE_CONTRACTS=OFF`; такая проверка ограничена.

Исполняемые файлы:

- `build/iot-id-service/iot-id-service` — сервис регистрации;
- `build/iot-id-service/iotid-mosquitto-auth.so` — плагин брокера;
- `build/ids/ids-poc` — отдельный демонстрационный CLI IDS;
- `build/gateway/senso-gateway` — шлюз;
- `build/gateway/senso-platform-sender` — исходящий MQTT-клиент.

## Документация

- [Интеграция с настоящим backend и демонстрация](docs/backend-integration.md)
- [Архитектура и контракты](docs/architecture.md)
- [Развёртывание и подключение к платформе](docs/deployment.md)
- [Тестирование и ограничения](docs/verification.md)
- [Code Style и правила работы с Git](CONTRIBUTING.md)
- [REST API IoT-ID](iot-id-service/api/openapi.yaml), [требования IoT-ID](iot-id-service/docs/requirements.adoc)
- [Описание IDS](ids/README.md), [тесты и метрики IDS](ids/docs/test-results.md)

README и отчёты отдельных компонентов также сохраняют исторические команды автономных PoC; для объединённой сборки используйте этот README. Лицензию и права публикации следует согласовать с командой; новая лицензия не назначена.
