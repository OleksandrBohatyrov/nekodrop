# 4F · проверка OEM-пакета восстановления

[Модель, ссылки на Microsoft и ограничения](OFFLINE_OEM_PACKAGE.md) · [Что остаётся до испытаний](IMPLEMENTATION_PLAN.md#что-осталось-до-передачи-файла-на-устройстве)

База 84f6306051b432066b5acd2146a6a36933c19921. Ветка feature/rtl8852ae-support. [Первый прогон](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51805511135/job/160158280046) на 9ae75c8fdc90c4885f266c7fd03cea5d120c4a8e завершился ошибкой. Из 47 тестов восстановления прошли 46. При замене Install.NTamd64.Services на Other.Services пакет отклонялся, но результатом был Identity вместо Inf. Исправлена проверка полного набора секций до сверки производителя, модели и службы. Добавлена подмена Models.NTamd64 на Models.NTarm64 без изменения Manufacturer.

[Итоговый запуск](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51805847343) для 0c2131203cd82d02ad6089fe15badb2b505db6df завершён успешно. Сверены head_sha, completed/success и [вывод задания Windows](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51805847343/job/160159345343), включая ранее упавший тест wrong_platform_or_dependencies_are_not_inferred.

| Проверка | Локально | Windows CI |
|---|---|---|
| Rust recovery_journal, 35 предыдущих и 12 новых проверок | Только CI | 47/47, 104 отфильтрованы |
| Rust card_catalog | Только CI | 15/15, 136 отфильтрованы |
| C# CardCatalog | Только CI | 11/11 |
| PowerShell, выбор устройства | 11/11 | 11/11 |
| PowerShell, INF и контроль очистки | Успех | Успех |
| Модель recovery.ps1 | 37/37 | 37/37 |
| restore.ps1 -SelfTest | PowerShell 7 прошёл | PowerShell 7 и Windows PowerShell прошли |

Фильтры Rust относятся к одной временной сборке. Команда для испытаний журнала — `cargo test --locked -p nekodrop-service --lib recovery_journal:: -- --test-threads=1`. Полная сборка приложения, весь workspace Rust и CTest радио не выполнялись. GitHub Actions предупредил о переходе actions/checkout@v4 с Node.js 20 на 24.

## Что проверено

1. Успешный разбор согласованного комплекта и контроль метаданных исходного пакета. Обязательны точный PCI ID Lenovo, класс, платформа, поставщик, связанная служба и версия.
2. Отказ при чужих SUBSYS, REV и DEV, сокращённом ID, ложном совпадении в комментарии или списке совместимости, разорванных ссылках на файлы и секции, неизвестных зависимостях и дубликатах.
3. Отказ при недостающем, пустом или слишком большом файле, неожиданном пути, подмене файла и устаревшем каталоге. При согласованной замене SYS, тестового CAT и внешней суммы пакета новый снимок не создаётся.
4. Замена образа до и после записи Intent не достигает исполнителя. Повторная проверка уже подтверждённого состояния Verified также требует доступного согласованного образа. Порядок файлов контролируется внешним SHA-256 сохранённого контейнера.

## Состав и ограничения

В rust/crates/nekodrop-service/src/recovery_journal добавлены [oem.rs](../../rust/crates/nekodrop-service/src/recovery_journal/oem.rs) и [oem/tests.rs](../../rust/crates/nekodrop-service/src/recovery_journal/oem/tests.rs) под GPL-2.0-only. Обновлены recovery_journal.rs, recovery_journal/tests.rs и recovery_journal/coordinator/tests.rs. В [workflow](../../.github/workflows/rtl8852ae-readiness.yml) добавлен контроль количества тестов OEM. Новых зависимостей, сторонних исходников и бинарников драйвера нет. После итогового прогона менялась только документация.

Локально SHA-256 тестового каталога независимо пересчитан в PowerShell по байтам образца и совпал с эталоном. Настоящие INF, CAT и SYS с ноутбука не считывались. Подпись, действительность сертификатов, полный набор файлов пакета Lenovo и успешная привязка Windows не проверялись. На стенде нет установщика драйвера и сетевой загрузки недостающих компонентов. При недостающих данных восстановление отклоняется. Физических действий не выполнялось. K7 остаётся открыт для реального оборудования.
