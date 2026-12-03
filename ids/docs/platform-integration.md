# Интеграция IDS в Senso Platform

Ядро `ids-core` остаётся библиотекой C++17. CLI `ids-poc` — воспроизводимый
тестовый стенд, не MQTT-сервис. Реальный шлюз вызывает `Detector::ingest`,
`Detector::tick` и `Detector::setState` в одном потоке или сериализует вызовы.
`EnvelopeAtUtc` принимает UTC-время обнаружения и отправки, `bootId` и `seq`
из общего контекста шлюза; CLI сохраняет исторические часы для тестов.
Повторная отправка использует сохранённый JSON, а не новый вызов сериализации.

Контракты: https://github.com/senso-platform/senso-contracts . Ветка backend
`develop`, просмотренная 03.12.2026, ссылается на ревизию
`6269c2417203b7cbb1c3f1ce740ae256242797b5`. Сверить с актуальным backend
перед merge. Для интеграционной сборки из корня IDS:

```bash
git clone https://github.com/senso-platform/senso-contracts.git ../senso-contracts
git -C ../senso-contracts checkout --detach 6269c2417203b7cbb1c3f1ce740ae256242797b5
cmake -S . -B build-platform -DBUILD_TESTING=ON \
  -DIDS_CONTRACTS_DIR="$(realpath ../senso-contracts)" \
  -DIDS_REQUIRE_PLATFORM_CONTRACTS=ON
cmake --build build-platform -j2
ctest --test-dir build-platform --output-on-failure
```

Для общего репозитория предпочтительно использовать имеющийся submodule
контрактов, а не дополнительный clone. При отсутствии внешних схем обычная
PoC-сборка проверяет локальный снимок; режим `IDS_REQUIRE_PLATFORM_CONTRACTS`
запрещает тихий fallback при тестировании интеграции.

Публикация: `senso/v1/gw/{gatewayId}/events`, `SECURITY_EVENT`, QoS 1,
retain=false. MQTT-логин совпадает с `gatewayId`. Платформенный транспорт,
общая постоянная очередь, PUBACK, TLS, `GATEWAY_STATUS`/LWT и политика повторов
остаются задачей интеграции со шлюзом. Детектор получает только доверенные
нормализованные измерения и актуальные локальные состояния. Время окон —
steady_clock; UTC — отдельно. Не передавать регистрационные секреты в JSON.

`deviceId` должен быть одинаков для обнаружения, телеметрии и IDS. Локальный
UUID IoT-ID удовлетворяет шаблону платформы, но выбор соответствия внешнего
ID и локального UUID согласуется с командой. Локальный ACTIVE означает допуск
на шлюзе, а платформенный ACTIVE — подтверждение владельцем; это разные статусы.
