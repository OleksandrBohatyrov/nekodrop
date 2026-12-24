# 3Q. Проверка передачи виртуальных файлов

Ветка `feature/rtl8852ae-support`. Чистая база `fe9eb92bdd81bf85df1750b930fb11bfc02ba4b3`. Реализация `bdde08bd4665ee1d352959a8b3a4544ad8a92098`. [Схема, источники и ограничения](OWL_OFFLINE_TRANSFER.md).

## Изменения

В rtw89radio/experimental/rtl8852a изменены offline_link.h и offline_link.cpp для отдельного приёма данных. В awdld обновлены client.c, server.inc, run.py, integration.cmake, owl/CMakeLists.txt и owl/discovery.c. Добавлен owl/exchange.c. Существующий workflow подхватывает новые тесты через CTest без изменений конфигурации.

## Локальные результаты

| Проверка | Результат |
|---|---|
| Release с зависимостями 3P | 48/48 |
| Без внешних исходников | 26/26 |
| Вариант 3O без библиотеки OWL | 36/36 |
| Debug ASan, фильтр ax.awdld, ax.awdl_link и ax.owl | 19/19 |
| Debug UBSan, тот же фильтр | 19/19 |
| Шесть новых тестов по десять раз с тремя параллельными заданиями | 60/60 |

Для повторения использовать [сборку 3P](OWL_OFFLINE_DISCOVERY.md) и `ctest --test-dir build/ax -C Release -R "ax[.]owl[.]file" --no-tests=error --output-on-failure`.

| Сценарий | Наблюдение |
|---|---|
| clean, reorder, duplicate | Оба образа совпали побайтно за один раунд, дубликат учтён один раз |
| loss, corrupt | За два раунда приняты 2049 и 2560 байт. Повторно запрошены разные блоки в двух направлениях |
| exhausted | За два раунда оба узла отказались принять неполный файл. Принято 0 байт |

В каждом запуске проверены отказы при подмене назначения, BSSID, LLC, EtherType и длины IPv6. Старый вход для объявлений отвергает Data. После остановки обе модели освободили владение.

## GitHub Actions

[rtl8852a-offline № 51649658405](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51649658405) завершён со статусом success. По журналам проверены SHA исходников и итоговые строки CTest.

- [3Q](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51649658405/job/159652173619) — 48/48, включая все шесть ax.owl.file. Сборка MSVC 19.52.37032.0 и GNU C 15.2.0.
- [Контрольная версия Stage 2](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51649658405/job/159652173169) — 11/11 на `2bd2b3eca4a411ab3385e4006dc855ab946107e0`.

Автономные критерии 3Q выполнены. Поддержка RTL8852AE в каталоге не включена. Передача через физический адаптер, совместимость с устройствами Apple, AirDrop и возврат штатного Wi-Fi не проверялись. Полная сборка приложения и драйверы в испытания не входили.
