# RTL8852AE · результаты этапа 3D

База — чистая ветка feature/rtl8852ae-support на `206aada971cdf0c371d8c8d78a450a60b0dd2929`. В экспериментальном проекте добавлены rings.h, rings.cpp, rings_tests.cpp и цель CMake rtl8852a_rings_selftest. В buffers.h добавлена проверка соответствия профиля и модели питания. Исходные тесты и workflow не менялись.

[GitHub Actions № 51122247196](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51122247196) завершился со статусом completed / success. В обоих журналах подтверждены SHA и результаты CTest.

| Проверка | Результат |
|---|---|
| [3D, MSVC 19.52.37032.0 Release x64](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51122247196/job/157870665880), `9aa4c710b174d2fe9c90e95a0d2c51ca65766b9c` | 16/16, включая ax.rings |
| [Историческая версия этапа 2](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51122247196/job/157870665319), `2bd2b3eca4a411ab3385e4006dc855ab946107e0` | 11/11 |
| Локальная сборка Clang Release с devourer | 16/16 |
| Локальная сборка Clang Debug с devourer, -Werror и UBSan | 16/16 |
| Отдельная сборка теста колец с ASan, -Wall -Wextra -Wpedantic -Werror | PASS, выход 0 |

В ax.rings проверены все 13 слов BD RAM, эталонные байты TXBD и RXBD, поля отдельного RPP, неполные записи и выход за 32-битную границу. На каждом из 15 колец глубины 256 тест занимает 255 слотов, проверяет отказ при переполнении, освобождает слоты в порядке FIFO и проводит индексы через ноль. После повторного занятия слота старое подтверждение отклоняется. Отдельно проверены глубины 2 и 3, ошибки зависимостей, смена ID, отказ от профиля, повторная остановка и удержание очередей при тайм-ауте BUSY2.

[Архитектура и ограничения](RING_ARCHITECTURE.md) описывают условные адреса и индексы. Фактическая передача, привязка отчётов к TXWD, DMA, аппаратная остановка и AirDrop не проверялись. Сохраняются вопросы [прошивки](FIRMWARE_LICENSE.md) и [Windows-транспорта](TRANSPORT_DECISION.md). Каталог и рабочие реализации не менялись, RTL8852AE остаётся неподдерживаемым.
