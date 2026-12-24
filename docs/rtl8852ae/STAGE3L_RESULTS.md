# 3L. Приёмка автономных ограничений запуска

Ветка `feature/rtl8852ae-support`. [Устройство модели и лицензия](SAFETY_HARDENING.md) · [Реестр блокеров](HARDWARE_INTEGRATION_GAPS.md).

## База и изменения

На чистой базе `1023551603cdae76c6021f3a7f0782ca7c933c9b` повторно запущен сохранённый диагностический тест [3K](STAGE3K_RESULTS.md). Подтверждены two_ready=1, both_hold=1, old_quarantined=1 при new_ready=1, busy2_reached_board=1 и first_idle_failure_at_close=1.

Код `4b9fbe8834ff7b3785d6af9bf3df8d111d38f0f7` изменяет только `rtw89radio/experimental/rtl8852a/`. Владение реализовано в mock.h и bringup.h/cpp, проверка простоя в lifecycle.h/cpp, подготовка колец и разрешение очередей в rings.h/cpp и mailbox.cpp. В bringup_tests.cpp расширен ax.bringup и добавлен ax.safety через CMakeLists.txt. Текущий workflow автоматически запускает все тесты CTest.

[Первый прогон](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51603660568) завершился успешно, 26/26 и 11/11. MSVC выдал C4389 при сравнении optional<unsigned> с int. В `776b02df6883468b7580b870bb36597edfa080e7` изменены только две константы в тесте на 100u. Ниже результаты повторной проверки.

## Локальная проверка

Windows x64, CMake 4.5.1, Clang 23.1.8. Повторно собраны три каталога изолированного проекта через `cmake --build <dir>`, затем `ctest --test-dir <dir> --no-tests=error --output-on-failure`. Для отдельного запуска применим фильтр `-R "^ax[.](bringup|safety)"`.

| Набор | Итог |
|---|---|
| Release без внешних эталонов | 22/22 |
| Release с DEVOURER_SOURCE и AX_TABLE_SOURCE | 26/26 |
| Debug с эталонами, -Werror и UBSan без восстановления | 26/26 |
| Отдельная сборка bringup с ASan, -Werror и таблицами | 3/3 режима, без аргументов, --safety и --linux |

## Что проверено

- Конкурирующий Cycle отклонён во всех 37 точках, включая discovery_off, и после готовности. Проверены независимая шина, повторный запуск после закрытия, уход владельца без shutdown и уничтожение после ошибки остановки.
- В каждой точке отдельно введены отмена, ошибка доступа, потеря устройства и исключение наблюдателя. Проверены повторное закрытие и состояние шины. Это детерминированное чередование вызовов, без стресс-теста потоков.
- Проверены 32 позиции ошибок доступа в четырёх последовательностях stop_a. Для обоих проходов отдельно проверены крайние биты TX1, оба TX2, RXQ и RPQ с задержками 100, 101 и 201 мкс. Неиспользуемые биты не блокируют запуск.
- Для BD RAM проверены 0, 100, 101 мкс и отсутствие ответа. При отказе нет sections, wcpu или ready в соответствующем проходе. Отдельно проверен timeout запуска вместе с access_failed при очистке.

## GitHub Actions

[Повторный запуск rtl8852a-offline](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51603975423) по событию push. Эталоны CI закреплены в [workflow](../../.github/workflows/rtl8852a-offline.yml) на devourer `5392cec53545c352c12bdf42880c4941c844d592` и Linux `7d0a66e4bb9081d75c82ec4957c50034cb0ea449`.

Статус workflow и обоих заданий — completed / success. В журналах MSVC 19.52.37032.0 сверены строки Testing source и итоги CTest. C4389 больше не наблюдалось.

| Проверенный исходный код | Результат |
|---|---|
| [3L](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51603975423/job/159499381579) `776b02df6883468b7580b870bb36597edfa080e7` | 26/26, включая ax.safety, ax.bringup и ax.bringup.linux |
| [Исторический Stage 2](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51603975423/job/159499380901) `2bd2b3eca4a411ab3385e4006dc855ab946107e0` | 11/11 |

## Предел приёмки

Только автономная модель K1/K2. Производственный каталог, установщик, INF, драйверы и настройки Windows не менялись. Проверки приложения, реальной шины, прошивки, DMA, RF и AirDrop не проводились. Переход к испытаниям устройства закрыт.
