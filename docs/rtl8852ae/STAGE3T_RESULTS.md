# 3T. Приёмка TCP/IP и сквозной передачи NekoDrop

Ветка `feature/rtl8852ae-support`. Исходная база `f239823d886756dce3864283d9093899386f322e`. Проверенная реализация `48695f49e83ad528ae4f29ad67be023ff7636e68`. [Схема, источники и ограничения](OFFLINE_TCP_IP.md).

## Подтверждённый результат

[GitHub Actions rtl8852a-offline № 51654286690](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51654286690) завершился успешно. Проверены head_sha, Testing source и журналы обоих заданий.

- [3T на Windows](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51654286690/job/159667689076) — CTest 50/50 и Cargo 16/16. Из них пять новых сценариев TCP/IP, семь TLS и четыре HTTP. Ещё 53 теста библиотеки исключены фильтром.
- [Контрольная версия Stage 2](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51654286690/job/159667688519) — CTest 11/11 на `2bd2b3eca4a411ab3385e4006dc855ab946107e0`.

| Сценарий | Наблюдение |
|---|---|
| upload | 39 исходящих TCP-сегментов на соединении передачи, после распаковки совпали 8193 байта |
| lost_segment | Стек повторил 1220 байт с номером последовательности 1998324493. Совпали и повтор, и весь файл. 42 исходящих сегмента |
| reordered_duplicate | Следующий сегмент был доставлен дважды до сегмента 1998324493. После сборки совпали все 8193 байта |
| declined | Отказ получателя завершил запрос без сохранения файла |
| changed_receiver | Смена сертификата остановила отправку до /Ask. На втором соединении получено 0 байт HTTP |

Во всех пяти сценариях проверены одноадресный DNS-SD по UDP, отдельные TCP-соединения для обнаружения и передачи, согласование TLS 1.3, открытие и закрытие TCP в обе стороны, освобождение состояния и отзыв объявления. Числа сегментов относятся к конкретному запуску.

## Исправления CI

[Первый запуск](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51653325682) прошёл CTest, но Cargo потребовал обновить временный lock-файл. [Второй запуск](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51653776363) остановил проверку при обнаружении четырёх недостающих записей defmt. После сверки с архивами и индексом crates.io версии и контрольные суммы закреплены. Финальная сборка прошла проверку состава зависимостей и cargo test --locked.

## Локальные проверки и изменения

- Release 50/50, без внешних исходников 26/26, конфигурация 3O 36/36.
- В ASan и UBSan по 21/21 для ax.awdld, ax.awdl_link и ax.owl. Транспортный тест ax.owl.ip выдержал десять повторов. Rust запускался только в CI.
- В rtw89radio/experimental/rtl8852a обновлены offline_link.h и offline_link.cpp, в awdld — integration.cmake, server.inc, run.py, owl/exchange.c, airdrop/prepare.py, airdrop/session.rs и airdrop/tls.rs. Добавлены airdrop/network.rs и airdrop/network.lock. Обновлён .github/workflows/rtl8852a-offline.yml.

Автономные критерии 3T выполнены. Поддержка физического RTL8852AE в каталоге не включена. Системный сетевой стек Windows, multicast, Apple ID, настоящий iPhone, радиообмен и восстановление Wi-Fi не проверялись. Приложение и драйверы не менялись.
