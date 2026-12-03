# Code Style и разработка

В основе [Google C++ Style Guide](https://google.github.io/styleguide/cppguide.html). Все C++ исходники и заголовки используют корневой `.clang-format`: Google, C++17, отступ 2 пробела, 80 колонок по умолчанию. CI использует clang-format 18 (Ubuntu 24.04).

```bash
bash scripts/format-cpp.sh --apply
bash scripts/format-cpp.sh --check
cmake --build build -j2
ctest --test-dir build --output-on-failure
```

Для нового кода: типы и методы `DeviceService`, `RegisterDevice()`; локальные переменные `device_id`, члены класса `device_id_`, константы `kMaxQueueSize`; заголовки с защитой от повторного включения; RAII для ресурсов, явное владение. Сохранять семантику публичных API, JSON и SQL. Форматтер не переименовывает идентификаторы; исторические имена IoT-ID/IDS сохраняются для совместимости. Переименование — отдельный review с тестами. Полное соответствие всем семантическим рекомендациям Google не заявлено.

Используйте ветку под задачу, небольшой diff, отдельные коммиты для логики и стиля. `git diff --check`, сборка, полный CTest и форматирование обязательны перед PR. Контракты — отдельный submodule; не редактировать их локально и не менять ревизию без согласования с backend. Секреты, реальные БД, build, .venv и дампы в Git не добавлять. CI описан в `.github/workflows/ci.yml`.

При первом импорте архива создайте submodule согласно README; проверьте `git ls-files --stage contracts` (режим 160000), `git status --short`, `git diff --cached --stat` после `git add .`. Не используйте force push. Если удалённый репозиторий уже содержит историю, сначала согласуйте импорт с командой.
