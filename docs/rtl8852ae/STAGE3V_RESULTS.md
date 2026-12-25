# 3V · результаты итоговой проверки

**Аудит завершён. Аппаратный допуск закрыт.** [Матрица доказательств](FINAL_OFFLINE_READINESS_AUDIT.md) · [План](HARDWARE_INTEGRATION_PLAN.md)

Ветка feature/rtl8852ae-support. На старте рабочее дерево чистое, HEAD совпадал с origin. От базы f1eb0090fb7987bf59482dd135b1b550ffd6ba40 до 76a270486b5b6b2e79ef5c4780f7b49f56a35942 изменены 61 файл экспериментального каталога, 51 файл документации и один workflow rtl8852a-offline. git diff --check прошёл. Изменений штатного приложения, драйверов, INF и установщика нет.

## Повторные проверки

| Среда | Ревизия | Итог |
|---|---|---|
| Локально Release | 76a270486b5b6b2e79ef5c4780f7b49f56a35942 | CTest 51/51, 4,53 с |
| Локально Debug UBSan | та же | CTest 51/51, 5,38 с |
| Локально Debug ASan | та же | CTest 51/51, 6,89 с |
| [Windows CI 3U](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51746526459/job/159969375650) | 9736523209305aa6d3d708de5dc1a116303b3e32 | CTest 51/51, Rust 20/20 выбранных, 53 отфильтрованы |
| [Контроль этапа 2](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51746526459/job/159969376033) | 2bd2b3eca4a411ab3385e4006dc855ab946107e0 | CTest 11/11 |

Для [запуска 51746526459](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51746526459) повторно сверены head_sha, completed/success, обе строки Testing source и итоги журналов. Включены четыре сценария mesh. Между 97365232 и 76a27048 разница только в четырёх документах. Это существующий CI для кода 3U. Новый CI для документации 3V не запускался. Локально Rust и полная сборка приложения не запускались.

Локальные прогоны использовали три чистых каталога CMake/Ninja вне репозитория, llvm-mingw Clang 23.1.8, C++ с -Werror, отдельные сборки с -fsanitize=undefined и -fsanitize=address без восстановления после ошибки. Источник сборки — rtw89radio/experimental/rtl8852a. Заданы AX_WINAWDL_SOURCE, AX_OWL_SOURCE, AX_RADIOTAP_SOURCE, DEVOURER_SOURCE и AX_TABLE_SOURCE. После сборки выполнен ctest --test-dir <каталог> --no-tests=error --output-on-failure. Это одни и те же 51 проверки в трёх конфигурациях.

В прямых таблицах импорта 12 локальных Release EXE через llvm-objdump -p не найдены DeviceIoControl, SetupDi*, Wlan*, OpenSCManager, socket или WSAStartup. Такая проверка не охватывает транзитивные зависимости, динамическое разрешение функций, Python и Rust. Она дополняет просмотр кода. Полный awdld.exe, служба и драйверы не запускались.

## Источники и предел воспроизводимости

Пины взяты из [workflow](../../.github/workflows/rtl8852a-offline.yml). Локальные копии внешних деревьев без .git, их HEAD независимо подтвердить нельзя. Для rtw8852a_table.c повторно получен SHA-256 727a08524441ebe8bedd910681a7c6ec6e256b2dfa0f7a1360d2cdcae031ab97.

- Linux rtw89 7d0a66e4bb9081d75c82ec4957c50034cb0ea449 и devourer 5392cec53545c352c12bdf42880c4941c844d592. См. [сравнение AX](AX_PROTOTYPE.md) и [лицензирование](FIRMWARE_LICENSE.md).
- winawdl 0db7031589dc2bca03c0893db341176376962047, OWL da255a70f221784c836d943dd3f243bc798f223b, radiotap-library 94984dd829a605a2d7af55241145c159607f3b30. См. [разделение клиента GPL-3.0-or-later и сервера GPL-2.0-only](AWDLD_OFFLINE_CLIENT.md), [источники OWL](OWL_OFFLINE_DISCOVERY.md), [TLS](OFFLINE_TLS.md), [TCP/IP](OFFLINE_TCP_IP.md) и [smoltcp 0.12.0, 0BSD](OFFLINE_MULTI_PEER.md).

В 3V добавлены этот отчёт, FINAL_OFFLINE_READINESS_AUDIT.md и HARDWARE_INTEGRATION_PLAN.md. Обновлены IMPLEMENTATION_PLAN.md и HARDWARE_INTEGRATION_GAPS.md. Новых заимствований кода и бинарных файлов нет. Устройство не открывалось, настройки Windows не менялись. K1–K8 для целевой платы остаются открытыми.
