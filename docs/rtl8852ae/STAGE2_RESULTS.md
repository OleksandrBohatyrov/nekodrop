# RTL8852AE · результаты этапа 2

**Автономный прототип прошёл локальные проверки. Облачный критерий приёмки открыт.** Поддержка RTL8852AE в продукт не добавлялась. Работа Wi-Fi, Bluetooth, AirDrop и возврат OEM-драйвера на этой плате не проверялись.

## База и изменения

Ветка `feature/rtl8852ae-support` в форке OleksandrBohatyrov/nekodrop. Исходный HEAD `f1eb0090fb7987bf59482dd135b1b550ffd6ba40` (v3.6.1 Preview). В начале были три неотслеживаемых документа этапа 1. Они сохранены отдельным коммитом `d7666699ec8fca89b5dc6894c69d5503b3ad656d`, который служит родителем этапа 2. Для исходного SHA запрос Actions форка не показал запусков. Готовых локальных результатов сборки не было.

| Файлы | Что изменилось |
|---|---|
| `rtw89radio/experimental/rtl8852a/CMakeLists.txt` | Добавлены самостоятельный проект и цель rtl8852a_selftest |
| В том же каталоге `chip.h`, `descriptors.h`, `descriptors.cpp`, `lifecycle.h`, `lifecycle.cpp`, `mock.h` | Точная конфигурация фикстуры, форматы, конечный автомат и зависимости в памяти |
| Там же `fixtures.h`, `tests.cpp`, `compare_devourer.cpp` | Контрольные байты, отказы, регрессия BE, сравнение с B |
| `.github/workflows/build.yml` | Отдельное задание rtl8852a-offline на windows-2025 для PR с подходящими путями и workflow_dispatch. Дополнительный checkout закреплён по SHA и ограничен четырьмя заголовками |
| `docs/rtl8852ae/` | Добавлены [AX_PROTOTYPE](AX_PROTOTYPE.md), [TRANSPORT_DECISION](TRANSPORT_DECISION.md), этот отчёт. Обновлён [план](IMPLEMENTATION_PLAN.md). [Исследование](RESEARCH.md) и [протокол испытаний](HARDWARE_VALIDATION.md) сохранены |

## Локальные прогоны

Владелец разрешил исключение из облачного порядка CLAUDE.md для автономных C++ проверок. Использовались временные инструменты вне дерева, Windows x64, LLVM-MinGW Clang 23.1.8, CMake 4.5.1, Ninja 1.13.2. Старые тесты собраны напрямую C++20. Для rtw89_selftest при первом ручном связывании не хватало реализации RegProxy, после подключения штатных исходников radiocommon сборка прошла без правок продукта.

| Прогон | Результат |
|---|---|
| База и повторно после изменений, `rtw89radio/tests/rtw89_selftest.cpp --fw-dir` | Оба выхода 0, 232 строки ok, проверки разбора прошивок и упаковки пройдены. Вывод идентичен, SHA-256 `3409a46ffd81840a55ae490f220c8cba9cd2fca30dbc1ca932cb3e910532fe1b` |
| База и повторно, `radiocommon/tests/radiocommon_selftest.cpp` | Оба выхода 0 |
| AX Release, только дерево NekoDrop | CTest 10/10 |
| AX Release, заголовки devourer из списка CI | CTest 11/11 |
| AX Debug с devourer, `-Werror -fsanitize=undefined -fno-sanitize-recover=all` | CTest 11/11, без срабатываний UBSan |
| `radio/tests` из [winawdl](https://github.com/raph559/winawdl/tree/0db7031589dc2bca03c0893db341176376962047/radio/tests) с закреплёнными заголовками devourer | 8/8, каждый процесс вернул 0. Пройдены block_ack_test, dma_address_test, reorder_buffer_test, outgoing_session_test, channel_width_test, rate_ladder_test, frame_capture_test, pipe_server_test. Это upstream без патчей сборки NekoDrop |

Для прежнего теста BE использовались пять файлов RTL8922A из [linux-firmware](https://gitlab.com/kernel-firmware/linux-firmware/-/tree/a1ebb5ad7eae3caca60b8b3db5792cf43339ba58/rtw89) с проверкой хешей по `scripts/fetch-deps.ps1`. Они служили данными парсера. Прошивка на устройство не передавалась. AX-тесты вообще не используют бинарные прошивки.

Отдельно во временном C-стенде проверены функции Linux v6.18 `rtw89_core_fill_txdesc`, `rtw89_core_query_rxdesc`, `rtw89_pci_fill_txaddr_info` с типами и операциями над битами вместо инфраструктуры ядра. WP составлен вручную. Совпали 64 байта и по восемь полей у двух RX-векторов. Этот разовый стенд не включён в CI. В репозитории сохранены фиксированные ожидаемые значения и их [привязка к источникам и лицензиям](AX_PROTOTYPE.md).

### Что проверяет CTest

* `ax.tx`, `ax.rx`, `ax.invalid`, `ax.bounds` проверяют побайтовое равенство, обе формы RX, CRC/ICV, каждый укороченный префикс, недопустимые поля, последнюю допустимую страницу, границы 32/64 бит и слишком малое окно.
* `ax.selection` отказывает при неверном VEN, SUBSYS, REV, для B852, B85B, C852, 8922, 892B, A85A, B851 и при неподдерживаемой фикстуре прошивки.
* `ax.shutdown`, `ax.timeout`, `ax.loss`, `ax.cleanup` проверяют последовательность и сохранение посторонних битов, каждый бит BUSY, крайний срок, потерю устройства на всех восьми шагах и внутри опроса, повторное закрытие, отказ записи и питания.
* `ax.regression` проверяет прежние помощники RX v2 и разбиение адреса v1 для 2045 байт. `ax.devourer` сравнивает два формата и четыре случая остановки. Разные сборки повторяют одни и те же сценарии.

### Воспроизведение

Для автономного прогона с уже доступным C++20 и Ninja из корня репозитория используются следующие команды. В обычном процессе репозитория сборка выполняется в Actions.

```powershell
cmake -S rtw89radio/experimental/rtl8852a -B build/ax-local -G Ninja -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release
cmake --build build/ax-local --target rtl8852a_selftest
ctest --test-dir build/ax-local --output-on-failure --no-tests=error
```

Для 11-й группы при конфигурации задать `-DDEVOURER_SOURCE=<корень devourer>` на ревизии `5392cec53545c352c12bdf42880c4941c844d592`. Локально путь указывал на копию четырёх заголовков, перечисленных в workflow. CMake не скачивает зависимости и не проверяет SHA произвольного локального каталога. В CI ревизию фиксирует checkout. YAML разобран локально, состав заголовков проверен сборкой. Просмотр импортов Release через llvm-objdump не выявил прямых вызовов DeviceIoControl, SetupDi или MapUserPhysicalPages.

## Границы приёмки

1. **Локально выполнено.** Эталонные байты, обе группы STOP/BUSY, ошибки и изоляция профилей проверены. Выбран собственный AX в rtw89radio. Реестр операций и открытые вопросы приведены в [решении](TRANSPORT_DECISION.md).
2. **Проверено статически.** Относительно исходного SHA неизменны app, rust, installer, driver, scripts, рабочие исходники, манифест и CMake rtw89radio. В `installer/install.ps1:94–95,242` и `installer/report.ps1:74–75` AE остаётся категорией rtl вне поддерживаемых ID. Встроенный каталог `rust/crates/nekodrop-service/src/card_catalog.rs:531–610` не получил 8852. Ручной подбор по семейству в `manual_profile:1098` требует отдельной проверки перед будущей интеграцией. Тест выбора модели не проверяет рабочую службу.
3. **Остаётся открытым.** GitHub Actions не запускался, push не выполнялся. Штатные MSVC/WDK и сборка с патчами winawdl не проверены. Локально отсутствовал комплект MSVC C++. Rust, .NET, установочные PowerShell-тесты и полный workflow вне согласованного локального исключения. Для выполнения критерия CI требуется успешный прогон rtl8852a-offline на этом изменении.
4. **Вне этапа 2.** Открыты BAR2, отображения DMA при IOMMU и аварийном завершении, допустимые операции PCI config, выбор и права на прошивку A, полный объём MMIO, питание, RF и возврат rtwlane6. Реальные драйверы, адаптер и параметры защиты не менялись. Этап 3 не начат.
