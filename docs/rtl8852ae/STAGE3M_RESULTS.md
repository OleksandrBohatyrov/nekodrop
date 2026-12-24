# 3M. Приёмка идентификации и контроля образа

Ветка `feature/rtl8852ae-support`. Исходное дерево чистое, база `77dfaede40d83b22999da4be8592ff455ebfd07c`. Коммит кода `101ed305a4c9b0ecae8e6e2a1daef2b3b14b8f5e`. [Архитектура и ограничения](IDENTITY_AND_INTEGRITY.md).

## Изменения

Изменены только семь файлов под `rtw89radio/experimental/rtl8852a/`. В compatibility.h задана политика, mock.h хранит номер экземпляра, bringup.h и bringup.cpp интегрируют проверки с 3L. Тесты добавлены в bringup_tests.cpp, policy.cmake и CMakeLists.txt. Существующий workflow запускает их через CTest.

| Тест | Проверенные условия |
|---|---|
| ax.identity | Полный ID, чужой VEN, DEV, SUBSYS и REV, неполные и похожие строки, A85A, B/C/8922, отсутствующий или неоднозначный выбор, две одинаковые платы, подмена экземпляра в каждой из 37 точек и перед shutdown |
| ax.compatibility | Нет файла, неверная длина, метка источника, назначение, ревизия, CV, неизвестный формат, изменение каталога и полезной нагрузки, замена между проходами и после проверки, неизвестный FEM и затёртые параметры платы |
| ax.policy | SHA-256 и длина синтетической константы, статические проверки Rust, C#, INF, установщика и JSON |

При первом локальном запуске ax.policy ожидал категорию supported-rtl для 8922. Установщик использует supported-rtw89. Исправлен тест, установщик не менялся. На временных копиях отдельно внесены шесть одиночных изменений. Проверка отвергла все шесть, включая подмену ожидаемого хеша и объявление 8852 или A85A в каждом из пяти источников.

## Локальные результаты

CMake 4.5.1, Clang 23.1.8, Windows x64. Повторная сборка через `cmake --build <dir>` и `ctest --test-dir <dir> --no-tests=error --output-on-failure`. Для выборочной проверки применим фильтр `-R "^ax[.](identity|compatibility|policy)$"`.

| Конфигурация | Пройдено |
|---|---:|
| Release без внешних эталонов | 25/25 |
| Release с эталонами Linux и devourer | 29/29 |
| Debug с эталонами, UBSan и -Werror | 29/29 |
| Отдельная сборка bringup с ASan и -Werror | 5/5 режимов |

ASan проверял запуск без аргументов, --linux, --safety, --identity и --compatibility. Наборы пересекаются.

## GitHub Actions

[rtl8852a-offline №51605219696](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51605219696), событие push. Эталоны Linux `7d0a66e4bb9081d75c82ec4957c50034cb0ea449` и devourer `5392cec53545c352c12bdf42880c4941c844d592` закреплены в [workflow](../../.github/workflows/rtl8852a-offline.yml).

Workflow и оба задания завершились со статусом completed / success. Проверены строки Testing source и итоги CTest в обоих журналах MSVC 19.52.37032.0.

| Исходный код | Результат |
|---|---|
| [3M](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51605219696/job/159503542233) `101ed305a4c9b0ecae8e6e2a1daef2b3b14b8f5e` | 29/29, включая ax.identity, ax.compatibility и ax.policy |
| [Stage 2](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51605219696/job/159503541567) `2bd2b3eca4a411ab3385e4006dc855ab946107e0` | 11/11 |

## Граница приёмки

Только автономная часть [K5 и K6](HARDWARE_INTEGRATION_GAPS.md). Тесты Rust, C#, CLI, сторонних плагинов, установщика и демона в исполнении не запускались. Не выполнялись операции с драйверами, адаптером, прошивкой производителя, DMA, RF или параметрами защиты. Аппаратная совместимость, законность поставки пакета и AirDrop на целевой плате не подтверждены.
