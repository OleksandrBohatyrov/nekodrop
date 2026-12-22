# RTL8852AE · результаты этапа 3A

Ветка `feature/rtl8852ae-support` была чистой на `1b48adf95173fbe6c9de3750e028037253e21b85`. Прототип соответствовал принятому SHA `2bd2b3eca4a411ab3385e4006dc855ab946107e0` из [предыдущего запуска](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51072630615).

## Результаты CI

[Запуск rtl8852a-offline № 51074519887](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51074519887) от 22 декабря 2026 года завершился с результатом completed / success. Событие push, попытка 1, windows-2025, Visual Studio 18 2026, MSVC 19.52.37032.0, x64 Release. В журналах проверены строки Testing source и итоги CTest.

| Дерево | SHA | Результат |
|---|---|---|
| [Этап 3A](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51074519887/job/157703373093) | `47fee5263d0f06011dbd09229947e0e53539a796` | 13/13 |
| [База этапа 2](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51074519887/job/157703373666) | `2bd2b3eca4a411ab3385e4006dc855ab946107e0` | 11/11 |

В workflow изменена только команда сборки изолированного проекта, чтобы собрать обе цели. Сохранились contents: read и devourer `5392cec53545c352c12bdf42880c4941c844d592`. Изменения C++ ограничены новыми firmware.h, firmware.cpp и firmware_tests.cpp в экспериментальном каталоге. В нём также обновлён CMakeLists.txt и добавлен integrity.cmake.

## Локальные проверки

LLVM-MinGW Clang 23.1.8, Ninja, CMake 4.5.1. В Release с devourer прошли 13/13. В Debug с `-Werror -fsanitize=undefined -fno-sanitize-recover=all` прошли 13/13. Обе цели используют `-Wall -Wextra -Wpedantic`. Отдельный запуск firmware_tests.cpp с firmware.cpp, `-Werror -fsanitize=address -fno-omit-frame-pointer` прошёл с кодом 0. Срабатываний ASan и UBSan не было.

* ax.firmware проверяет два образа с разными CV, метаданные, выбор при равенстве, пропуск MP и других типов, неизвестный CV, несовместимость, переполнение, перекрытие, неверные длины и версии заголовка, повторный разбор. Перебраны 174 неполных префикса и 1392 одиночные инверсии битов синтетического файла. Изменения допустимых полей могут оставаться структурно корректными.
* ax.integrity проверяет известный SHA-256 строки abc, отказ при ошибке размера и подмене одного байта. Все 11 прежних тестов остались без изменения.

## Подлинный файл и границы результата

Повторное получение [rtw89/rtw8852a_fw.bin](https://gitlab.com/kernel-firmware/linux-firmware/-/raw/a1ebb5ad7eae3caca60b8b3db5792cf43339ba58/rtw89/rtw8852a_fw.bin) по закреплённой ревизии linux-firmware `a1ebb5ad7eae3caca60b8b3db5792cf43339ba58` и независимый расчёт SHA-256 средствами .NET дали **1 428 272 байта** и `7EB1FE457F5A704B7A4F05A66C67CFA6AF2F1142566B640C8E402445D04B0159`. Локальный файл также прошёл проверку Get-FileHash и integrity.cmake.

Проверена только идентичность файла. Из-за [лицензионных ограничений](FIRMWARE_LICENSE.md) фактические версии образов, CV, разметка и совместимость подлинного файла с [парсером](FIRMWARE_ARCHITECTURE.md) не проверены. Отсутствуют поддержка динамических и security-секций, проверка содержимого секционных сумм и допуск поставки для Windows. Бинарные файлы в Git не добавлялись.

Рабочее приложение и драйверы не менялись. Поддержка AE по-прежнему отключена. Полная сборка продукта, загрузка прошивки, проверка адаптера, AirDrop и восстановление Wi-Fi в задачу не входили. Этап 3B не начат.
