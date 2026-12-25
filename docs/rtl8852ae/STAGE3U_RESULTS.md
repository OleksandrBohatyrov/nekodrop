# 3U. Приёмка multicast mDNS и IPv6 Neighbor Discovery

Ветка `feature/rtl8852ae-support`. Исходная база `647cf19eaf5fb7ee85957c3fba087c56e4d84783`. Проверенная реализация `9736523209305aa6d3d708de5dc1a116303b3e32`. [Схема, источники и ограничения](OFFLINE_MULTI_PEER.md).

## Подтверждённый результат

[GitHub Actions rtl8852a-offline № 51746526459](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51746526459) завершился успешно. Проверены head_sha, Testing source, строки обнаружения mDNS и NS/NA, результаты CTest и Cargo.

- [3U на Windows](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51746526459/job/159969375650) — CTest 51/51, Cargo 20/20. Четыре новых сценария, пять проверок TCP/IP, семь TLS и четыре HTTP. Ещё 53 теста библиотеки исключены фильтром.
- [Контрольная версия Stage 2](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51746526459/job/159969376033) — CTest 11/11 на `2bd2b3eca4a411ab3385e4006dc855ab946107e0`.

| Сценарий | Результат |
|---|---|
| first_receiver | Выбран fe80::7, распакованы и побайтно сверены 4097 байт. На fe80::8 нет TCP |
| second_receiver | Выбран fe80::8, сверены 4097 байт. На fe80::7 нет TCP |
| decline_no_fallback | fe80::8 отказал, каталог остался пустым, подключения к fe80::7 не было |
| withdrawn_no_fallback | После объявления с TTL 0 сервис fe80::7 исчез, fe80::8 сохранился. Передача не началась |

Во всех четырёх случаях обнаружены два сервиса, повторное объявление не создало лишней записи. В первых трёх случаях журнал подтвердил обмен NS/NA отдельно для соединений обнаружения и передачи. После отзыва обоих объявлений список пуст.

## Локальные проверки

Release 51/51, конфигурации без внешних исходников и без OWL 26/26 и 36/36. В ASan и UBSan по 22/22 для ax.awdld, ax.awdl_link и ax.owl. Тест ax.owl.mesh прошёл десять повторов. В отдельной проверке маршрутизации шесть синтетических кадров дали восемь точных копий у адресатов, включая две групповые передачи. Полные проверки протоколов Rust выполнялись только в CI.

## Изменения и ограничения

В rtw89radio/experimental/rtl8852a обновлены offline_link.h и offline_link.cpp. В awdld изменены client.c, integration.cmake, owl/exchange.c, run.py, server.inc, airdrop/prepare.py, airdrop/network.rs, airdrop/session.rs и airdrop/tls.rs. Добавлен airdrop/mesh.rs. В .github/workflows/rtl8852a-offline.yml проверяется наличие всех четырёх новых сценариев.

Критерии автономного этапа 3U выполнены. Узлы используют фиксированные адреса. Выбор задаётся сценарием, приёмник приложения активен только на выбранном узле. Графический интерфейс, реальное оборудование, Windows TCP/IP, совместимость с iPhone и восстановление Wi-Fi не проверялись. Код приложения, драйверы и производственный каталог не изменялись.
