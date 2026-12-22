# RTL8852AE в NekoDrop · исследование архитектуры

**Статус этапа 1 — исследование исходников.** На целевой плате ничего не запускалось. Поддержка отсутствует. [План реализации](IMPLEMENTATION_PLAN.md) и [протокол испытаний](HARDWARE_VALIDATION.md) описывают будущие работы.

База анализа — [OleksandrBohatyrov/nekodrop](https://github.com/OleksandrBohatyrov/nekodrop/tree/f1eb0090fb7987bf59482dd135b1b550ffd6ba40), ветка `feature/rtl8852ae-support`, коммит `f1eb0090fb7987bf59482dd135b1b550ffd6ba40`. Номера строк относятся к этому снимку или к явно указанной внешней ревизии.

## Решение

Предлагается добавить **отдельную реализацию RTL8852A поколения AX внутри `rtw89radio/`**. Сначала отдельная цель для офлайн-тестов, затем отдельный диагностический режим и только после проверки безопасного завершения — интеграция с демоном. Сохранить путь RTL8922A поколения BE изолированным. Ближайший эталон для PCIe и формата кадров — RTL8852BE в devourer. Эталон поведения конкретной микросхемы — Linux rtw89.

Выбор основан на объёме изменений под контролем форка. У devourer уже есть транспорт AX, но весь путь от выбора чипа до встроенных прошивок, HALBB и HALRF рассчитан на B/C. В дереве NekoDrop уже есть проверяемая отдельно инфраструктура rtw89 для внешней прошивки, диагностики, явного завершения и тестов. Разработка AX всё равно потребует нового низкоуровневого кода. Оценку пересмотреть после сравнения офлайн-прототипов по [критериям плана](IMPLEMENTATION_PLAN.md).

| Критерий | winawdl + devourer | rtw89radio |
|---|---|---|
| PCIe | Ближайшие кольца AX B, готовый Windows-транспорт. Нужна третья конфигурация с другим остановом и BD RAM | Переиспользуются RegProxy и DmaPool. Кольца AX и описатели предстоит реализовать |
| Инициализация A | Нет законченной ветки A. Требуется новый HAL и пересмотр разветвлений B/C | Можно напрямую сопоставлять функции с Linux AX. Питание, MAC, PHY и RFK от 8922A несовместимы |
| Прошивка | Встроенные образы B/C и собственный загрузчик | Есть выбор MFW, проверка границ и тесты. Нужны профиль A и проверка формата загрузки |
| Эксплуатация | Рабочая интеграция с каналом AWDL, цепочка патчей к двум внешним деревьям | Отдельный probe, явный выход с результатом очистки, исходники и CI в форке |
| Когда изменить решение | Появился проверяемый PCIe HAL A с допустимой лицензией и безопасным остановом, либо прототип показал существенно меньший объём нового кода при тех же проверках | Если Windows-транспорт не обеспечивает безопасный DMA, оба пути блокируются |

### Целевой экземпляр

По данным владельца — Lenovo 82JU, Ryzen 7 5800H, Windows 11 Home 26H2, сборка 26300.10251, Realtek RTL8852AE WiFi 6 802.11ax PCIe Adapter, служба `rtwlane6`, версия `6001.0.10.340`. Полный аппаратный ID — `PCI\VEN_10EC&DEV_8852&SUBSYS_485217AA&REV_00`. Поля подсистемы — устройство `4852`, производитель `17AA` ([формат Microsoft](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/identifiers-for-pci-devices)). Хвост пути конкретного экземпляра PnP, исходное и опубликованное имена INF, поставщик пакета, подпись, ресурсы и CV пока неизвестны.

Первая цель — On-Demand по [матрице совместимости](../COMPATIBILITY.md). Во время сессии Windows теряет Wi-Fi на этой карте. Concurrent, другие платы и второй Linux ID `A85A` вне первого эксперимента.

## Как на этой ветке запускается радио

[CLAUDE.md](../../CLAUDE.md), [навык add-wifi-card](../../.agents/skills/add-wifi-card/SKILL.md), [ADDING-A-CARD](../ADDING-A-CARD.md) и [HARDWARE](../HARDWARE.md) полезны для порядка работ. Ссылки на C# и старый каталог Intel требуют сверки с [ARCHITECTURE](../ARCHITECTURE.md), [HOW-IT-WORKS](../HOW-IT-WORKS.md) и фактической упаковкой.

1. `installer/install.ps1:1567–1578` регистрирует NekoDropService под LocalSystem через `nekodrop-engine.exe service`, резервный бинарник — `nekodrop-service-rs.exe`. Диспетчер в `rust/crates/nekodrop-engine/src/main.rs:39–54` вызывает Rust-службу. `app/service/` служит эталоном сравнения для CI.
2. Ниже префикс **S/** означает `rust/crates/nekodrop-service/src/`. `S/card_catalog.rs:128–166,531–606,855–913,1098–1130` определяет возможности, встроенные и ручные профили. `S/radio_backends.rs:44–54,288–305,341–344,439,491,588–621` связывает тип чипа, параметры, ширины и способ остановки. `S/supervisor_launch.rs:85–105,195–207` запоминает INF и состояние сети, затем передаёт устройство прокси. `S/supervisor_windows.rs:120–147,253–285` выполняет привязку. Возврат и восстановление соединения — `S/supervisor_handback.rs:19–160`, `S/wlan_backup.rs`.
3. Демон C++ обменивается кадрами с `awdld` по `\\.\pipe\winawdl-radio`, версия 3. Контракт в `radiocommon/include/radio_link.h:7–24` содержит HELLO, RX, TX, выбор канала, фильтр BSSID и адрес. Текстовые события для службы разбирает `S/control_parser.rs:262–276`. Wintun даёт AWDL интерфейс IPv6, AirDrop обслуживает `rust/crates/nekodrop-airdrop/`. Изменений в протоколе передачи файлов для A пока не выявлено.
4. `driver/regproxy/winawdl_regproxy.inf` задаёт UMDF 2.31.0, DLL и системный отражатель WUDFRd. `driver/regproxy/regproxy.c:80–100,115–120,205–224,259–269` выбирает крупнейший ресурс памяти от 8 КиБ, проверяет границы операций и при закрытии выполняет заранее заданные записи. `driver/regproxy/regproxy_ioctl.h:10–22` задаёт ABI v2, GET_INFO, BATCH и SET_CLOSE_OPS, до 32 операций завершения. Прокси не реализует DMA, IRQ или общий доступ к PCI config space. Список записей при закрытии не подтверждает остановку контроллера.
5. `installer/install.ps1:91–100,242,261` и `installer/report.ps1:71–80,142,552` знают имена `8852` и `A85A` со статусом `rtl` (нет поддержки). В активном каталоге, PCI INF, `installer/restore.ps1:30` и плане прошивок A нет. Диагностическое распознавание не даёт разрешения на привязку.

### Три места, где одного нового профиля недостаточно

- **Идентичность платы.** В `rust/crates/nekodrop-contracts/src/radio_manifest.rs:88–137,473–484` есть проверка `subsys` и `rev`. Однако `S/card_catalog.rs:789–845` при преобразовании внешнего манифеста в профиль теряет эти поля. Общий поиск профиля сравнивает только шину, поставщика и устройство. Ручной выбор B/C проверяет поставщика без специального запрета на AE. Защита требуется до общего поиска и повторно при привязке.
- **Проверка прошивки.** `S/supervisor_launch.rs:191–198` вызывает `ensure_firmware` до захвата. В `S/supervisor_windows.rs:387–413` типы Rtl8852 и Plugin пропускают эту проверку, а при отсутствии обоих исполняемых файлов CLI возможен успешный выход без проверки. Для A нужен самостоятельный тип и обязательная проверка образа до передачи карты.
- **Аварийный выход.** `S/process_runner.rs:752–846` содержит тесты штатного quit, ненулевого кода и принудительного завершения при тайм-ауте. В `S/supervisor_handback.rs:49–58` неуспешная остановка влияет на флаг unclean при условии `finish_scan_before_stop`. Перед включением DMA на A требуется отдельная проверка пути от ошибки очистки до запрета повторной привязки. Окончание процесса не доказывает прекращение DMA.

### Что уже реализовано

| Карта | Путь в NekoDrop | Что подтверждено в документации проекта |
|---|---|---|
| RTL8852BE, `B852/B85B` | `ChipKind::Rtl8852`, `nekodrop-radio-rtl.exe`, минимум профиля 0x10000, выход при закрытии pipe. AX без V1, DMA ниже 4 ГиБ | Для B852 описаны загрузка u2_nicce, RXQ/RPQ, передача в обе стороны и возврат драйвера. Отдельных доказательств для B85B здесь нет |
| RTL8852CE, `C852` | Тот же демон и тип, HAXI V1, другие адреса и дескрипторы. 1 МиБ BAR2 указан в HARDWARE, минимум профиля 64 КиБ | В COMPATIBILITY отмечены сборка и офлайн-проверки. Подтверждения на карте внутри NekoDrop там нет |
| RTL8922AE, `8922` | `ChipKind::Rtw89`, `nekodrop-radio-rtw89.exe`, минимум профиля 0x100000, опциональный `--country`, `QuitCheckExit` | [RTL8922AE.md](../RTL8922AE.md) описывает CV 1, RFE 1, прошивку -4, loopback, Block Ack и оба направления с iPhone. В каталоге есть также 892B, но `rtw89radio/src/rtw89_proxy.h` явно фильтрует 8922. Работу 892B из каталога вывести нельзя |

Все три профиля On-Demand. Флаги службы `supports_aggregate` и `supports_fast_send` выключены, при этом внутри демона могут быть собственные механизмы агрегации. Данные и показатели других плат нельзя переносить на AE. Источники — [матрица](../COMPATIBILITY.md), [описание оборудования](../HARDWARE.md), [авторы и PR](../CREDITS.md).

## Ревизии сборки и границы повторного использования

Источник закреплений — [scripts/fetch-deps.ps1](../../scripts/fetch-deps.ps1). Внешние исходники проверены отдельно от рабочего дерева. Сборка зависимостей не выполнялась.

| Компонент | Точная ревизия и роль |
|---|---|
| [raph559/winawdl](https://github.com/raph559/winawdl/tree/0db7031589dc2bca03c0893db341176376962047) | `0db7031589dc2bca03c0893db341176376962047` в `third_party/winawdl`. `radio/winawdl_radio.cpp`, `radio/CMakeLists.txt:14–33`, `radio/radio_link.h`, `driver/regproxy/regproxy_ioctl.h` |
| [xiaoyueRX/devourer](https://github.com/xiaoyueRX/devourer/tree/5392cec53545c352c12bdf42880c4941c844d592) | `5392cec53545c352c12bdf42880c4941c844d592` в `third_party/winawdl/upstream/devourer`. Скрипт явно заменяет ссылку winawdl на `raph559/devourer` с gitlink `8d936de2a3805ce126e5236349afe40e645aaf9b` |
| Истоки HAL в devourer | Gitlink `reference/rtl8852bu` → `josephnef/rtl8852bu@38fc5a310f775d40074f4f02dfab988d5a8530e4`, `reference/rtl8852cu` → `josephnef/rtl8852cu@d0ec38db18832051329643f394d9220300f39a51`. Сборка использует уже включённые файлы HAL. Gitlink сам по себе не доказывает тождество генератора и всех включённых данных |
| [vcpkg baseline](https://github.com/microsoft/vcpkg/blob/e456309491fd875487bf02b8a0dca76c1b1b00cc/versions/baseline.json) | `winawdl/deps/vcpkg.json` → `e456309491fd875487bf02b8a0dca76c1b1b00cc`, libusb 1.0.30, pkgconf 3.0.3#1. Это база портов, версия самого vcpkg берётся из окружения |
| AWDL | `scripts/build-awdl.ps1` и `scripts/patch-awdl.py`, [OWL](https://github.com/seemoo-lab/owl/tree/da255a70f221784c836d943dd3f243bc798f223b) `da255a70f221784c836d943dd3f243bc798f223b`, [radiotap-library](https://github.com/radiotap/radiotap-library/tree/94984dd829a605a2d7af55241145c159607f3b30) `94984dd829a605a2d7af55241145c159607f3b30`. Wintun 0.14.1 по `winawdl/scripts/fetch-wintun.ps1` с SHA-256 и проверкой подписи WireGuard LLC |
| Встроенный rtw89radio | Исходники закреплены коммитом NekoDrop выше. В просмотренных файлах и скриптах нет единого SHA ядра для исторического порта 8922A. Выбранные ниже SHA Linux — база исследования A |
| [linux-firmware](https://gitlab.com/kernel-firmware/linux-firmware/-/tree/a1ebb5ad7eae3caca60b8b3db5792cf43339ba58/rtw89) | `a1ebb5ad7eae3caca60b8b3db5792cf43339ba58` в PowerShell и `rust/crates/nekodrop-core/src/firmware.rs:18,215–240,405–410`. Для 8922A предусмотрены базовый файл и -1…-4. B/C получают прошивки из devourer |

`scripts/build-radio-rtl.ps1` применяет по порядку скрипты из `scripts/` — `patch-radio-rtl.py`, `patch-radio-usb.py`, `patch-radio-c822.py`, `patch-radio-win10.py`, `patch-radio-8821cu.py`, `patch-radio-c821.py`, `patch-radio-8821cu-throughput.py`. Первый включает B в изначально рассчитанном на C CMake, меняет работу с низкой памятью, сообщения о канале и поведение B по мощности, CCA и Bluetooth (строки 243–437). Перенос числовых значений B на A не обоснован.

В **devourer** см. `src/kestrel/ChipVariant.h:11–19`, `src/kestrel/KestrelUsbIds.h:77–88` (включает PCI), `src/WiFiDriver.cpp:345–385`, `src/PcieTransport.cpp:50–90`. Идентификатор кристалла 0x50 в `src/kestrel/RtlKestrelDevice.cpp` даёт строку 8852A. Фабрика AX выбирает лишь B/C. Ветвь по умолчанию транспорта может уйти в 88xx. Нельзя добавлять ID без полноценной ветви. `src/PcieTransportWin.cpp:143–222` открывает интерфейс с индексом 0, читает VEN/DEV, операции config space недоступны. `src/PcieDmaAx.cpp:22–92,179–208,456–543` и `src/PcieDmaAxDesc.h` полезны для сравнения адресов, TXWD 24/32 байта и ограничений DMA. `CMakeLists.txt:536–594`, `hal/hal8852b_fw.c`, `hal/hal8852c_fw.c`, `src/kestrel/KestrelFw.cpp:1018–1036` показывают выбор встроенных B u2/u3 NICCE и C u1/u2 NIC по ревизии кристалла.

В **rtw89radio/src/** `radio_rtw89_main.cpp:114–122,237–269` создаёт конкретный `Rtw8922a` и ищет 8922A. В `rtw89_fw.cpp:70–142,350–440,517–592` можно исследовать повторное использование проверки границ MFW, заголовков и секций. Требуют отдельных тестов выбор образа, ELM и формат FWDL. `rtw89_proxy.h`, `rtw8922a.cpp:459–490,1875–1904` дают образец управления ресурсами и аварийного закрытия. Общие кандидаты — `radiocommon/src/proxy.cpp`, `dma.cpp`, `radiocommon/include/pipe_server.h`, `awdl_rate.h`, `rx_ba_reorder.h` и логика сессий `rtw89_awdl_ba.h`. В `rtw89_regs.h`, `rtw89_txrx.h`, `rtw89_mac_phy.cpp`, `rtw89_phy_stage.cpp`, `rtw89_rfk.cpp`, `rtw89_rx.cpp`, `rtw8922a_power.inc` находятся решения BE. Их нельзя использовать для операций AX без доказательства совпадения.

## Linux rtw89 как технический эталон

Опорная версия — [Linux v6.18](https://github.com/torvalds/linux/tree/7d0a66e4bb9081d75c82ec4957c50034cb0ea449/drivers/net/wireless/realtek/rtw89), `7d0a66e4bb9081d75c82ec4957c50034cb0ea449`. Все имена в этом разделе относительно `drivers/net/wireless/realtek/rtw89/`. `Kconfig:66–73` и `Makefile:37–44` разделяют обвязку PCIe `rtw8852ae.c` и реализацию A из `rtw8852a.c`, `rtw8852a_table.c`, `rtw8852a_rfk.c`, `rtw8852a_rfk_table.c`.

### Почему B полезен как образец, но отдельное исполнение A обязательно

Сопоставлены [rtw8852ae.c](https://github.com/torvalds/linux/blob/7d0a66e4bb9081d75c82ec4957c50034cb0ea449/drivers/net/wireless/realtek/rtw89/rtw8852ae.c#L12-L95), [rtw8852be.c](https://github.com/torvalds/linux/blob/7d0a66e4bb9081d75c82ec4957c50034cb0ea449/drivers/net/wireless/realtek/rtw89/rtw8852be.c#L12-L69), `rtw8852ce.c:22–70`, `rtw8922ae.c:19–67` и соответствующие `chip_ops/chip_info` в `rtw8852a.c:2140–2340`, `rtw8852b.c:842–992`, `rtw8852c.c:2962–3097`, `rtw8922a.c:2821–2954`.

| Чип | PCIe и описатели | Особенности |
|---|---|---|
| A | AX, `rtw89_pci_ch_dma_addr_set`, `rtw89_pci_fill_txaddr_info`, базовые TXWD/RX, BA CAM v0 | `rtw89_bd_ram_table_dual`, маска исключённых TX-каналов 0, нужны второй регистр сброса указателей TXBD, STOP2 и BUSY2 |
| B | Тот же набор адресов и базовые функции TX/RX, BA CAM v0 | `rtw89_bd_ram_table_single`, исключены ACH4–7 и CH10–11, маски STOP1/BUSY1 с суффиксом V1, нет STOP2/BUSY2 и второго сброса |
| C | AX, набор адресов и TXWD v1, базовый RX, BA CAM v0 extended | Dual BD RAM, другой HAXI и формат адресной информации |
| 8922A | BE, `rtw89_pci_ch_dma_addr_set_be`, TXWD/RX v2, BA CAM v1 | Другая генерация MAC/PHY, нет таблицы AX BD RAM |

Обозначение BE в имени RTL8852BE означает вариант B с PCIe. Поколение MAC этого чипа — AX. Общие для A/B детали включают пакетный RXBD, восемь тегов, RXQ, очередь отчётов об освобождении RPQ и разбор `rtw89_pci_parse_rpp`. Dual BD RAM не означает одновременную работу Wi-Fi и AWDL.

### Последовательность и зависимости порта

1. **Ресурсы PCIe.** В [pci.c:3258–3355](https://github.com/torvalds/linux/blob/7d0a66e4bb9081d75c82ec4957c50034cb0ea449/drivers/net/wireless/realtek/rtw89/pci.c#L3258-L3355) Linux выбирает BAR2. Для A/B расширенная адресация DAC включается через PCI config при совместимом мосте (Intel либо ASMedia 2806 в этом снимке). Модель CPU не доказывает модель моста. В Windows первоначально ограничить **весь** диапазон каждого буфера 32 битами и проверить адреса, видимые устройству. AWE и `SeLockMemoryPrivilege` в `radiocommon/src/dma.cpp` обеспечивают работу со страницами, но не гарантируют корректность отображения DMA при IOMMU. Нельзя считать крупнейший BAR тождественным BAR2 без проверки ресурсов. [Microsoft о DMA remapping](https://learn.microsoft.com/en-us/windows-hardware/drivers/pci/enabling-dma-remapping-for-device-drivers).
2. **Идентификация.** `rtw8852ae.c` связывает 8852 и A85A с `rtw8852a_chip_info`. В `core.c:5939–5955` функция `rtw89_read_chip_ver` читает CV из SYS_CFG1, дополнительно различает ранние CAV/CBV по GPIO. PCI REV_00 не задаёт CV. На этапе определения CV никаких записей в eFuse.
3. **Питание, MAC и прошивка.** [core.c:6082–6108,6181–6227](https://github.com/torvalds/linux/blob/7d0a66e4bb9081d75c82ec4957c50034cb0ea449/drivers/net/wireless/realtek/rtw89/core.c#L6082-L6227) выполняет определение CV, питание, выбор прошивки, частичную инициализацию MAC, чтение eFuse/PHY-cap, выбор параметров платы и выключение питания. `mac.c:4045–4114` показывает, что **частичная инициализация уже включает DMA и FWDL до разбора eFuse**. Для полного запуска см. `core.c:5494–5549` и `rtw89_mac_init`. У 8922A в локальном демоне другой порядок. Нельзя обещать чтение eFuse в пассивной пробе.
4. **Транспорт.** `rtw8852a.c:20–63,388–396,2218–2240` задаёт HFC и DLE для загрузки и рабочего режима SCC, FIFO 458752 байт и последовательности питания. `pci.c:1428–1445,1684–1699,2910–3117,3200–3256` задаёт формат адресов, BD RAM, проверку idle, очистку индексов, включение и выключение AX, в том числе LTR для A. Сопоставить вызовы PCI config и управления питанием с возможностями UMDF. Нерешённая обязательная операция блокирует запуск. Для команд и кадров нужны собственные AX-дескрипторы по `core.h`, `txrx.h`, `pci.h`, `rtw89_core_fill_txdesc` и `rtw89_core_query_rxdesc` в `core.c`.
5. **Плата и радиотракт.** `efuse.c`, `rtw8852a.h`, `rtw8852a.c:569–630,761–775,1353–1405,2270–2300` определяют MAC, страну, RFE, кварц, TSSI и коррекции. Размеры eFuse в байтах — физический 1216, логический 1536, лимит 1152, PHY-cap 128 с 0x580. RFE определяет наличие внешних усилителей. `rtw8852a_table.c` содержит BB, Radio A/B, NCTL и параметры мощности. В `rtw8852a_rfk.c` и `rtw8852a_rfk_table.c` искать реализацию калибровок. При старте выполняются RCK, DACK, RX DCK, при смене канала — RX DCK, IQK, TSSI, DPK с координацией Bluetooth.
6. **Рабочий режим.** `rtw8852a_set_channel`, `rtw8852a_set_channel_help`, `rtw8852a_set_txpwr`, `rtw8852a_btc_set_rfe` в `rtw8852a.c`, а также `phy.c`, `regd.c`, `sar.c` задают точки для смены канала, управления мощностью и сосуществования. Upstream заявляет два пути RF, 2×2, 2,4/5 ГГц, 20/40/80 МГц, один контекст канала. Реальная антенная конфигурация Lenovo неизвестна. Первая проверка ограничена 20 МГц. Объявление страны телефоном не разрешает передачу. Потребуются фильтры адреса и BSSID, корректные ACK, RX-монитор, учёт TX-завершений и контролируемая смена каналов AWDL.

### Как выбрать прошивку

В [WHENCE](https://gitlab.com/kernel-firmware/linux-firmware/-/blob/a1ebb5ad7eae3caca60b8b3db5792cf43339ba58/WHENCE#L3693) есть оба файла. Размеры и SHA-256 получены для неизменённых файлов из закреплённой ревизии. Бинарные файлы в Git не добавлялись.

| Файл относительно linux-firmware | Байт | SHA-256 |
|---|---:|---|
| `rtw89/rtw8852a_fw.bin` | 1428272 | `7EB1FE457F5A704B7A4F05A66C67CFA6AF2F1142566B640C8E402445D04B0159` |
| `rtw89/rtw8852a_fw-1.bin` | 1958648 | `FDB5513CF7372440D7980A61AA4B753B192B056734A978458AE4A4EF7F4B2C1E` |
| `LICENSES/LICENCE.rtlwifi_firmware.txt` | 2115 | `A61351665B4F264F6C631364F85B907D8F8F41F8B369533EF4021765F9F3B62E` |

- **Предлагаемая начальная пара** — [v6.18, rtw8852a.c](https://github.com/torvalds/linux/blob/7d0a66e4bb9081d75c82ec4957c50034cb0ea449/drivers/net/wireless/realtek/rtw89/rtw8852a.c#L2207-L2245) и `rtw8852a_fw.bin`. Максимальный формат 0, `try_ce_fw=false`, `bbmcu_nr=0`, `needed_fw_elms=0`, таблицы A берутся из кода. `fw.c:528–551,592–654,916–978,1817–1885` различает формат файла, тип образа и версию заголовка. В MFW для NORMAL выбирается максимальный CV не выше аппаратного, без MP. Проверять размеры секций, команды FWDL, готовность WCPU, API H2C/C2H. При отсутствии подходящего образа прекратить запуск.
- **Вторая связка для сравнения** — [Linux c912c0c963de8cfd561de2f7711a06eb3a623f6c](https://github.com/torvalds/linux/blob/c912c0c963de8cfd561de2f7711a06eb3a623f6c/drivers/net/wireless/realtek/rtw89/rtw8852a.c#L2350-L2365). Здесь максимум уже 1, поиск в `fw.c:1102` идёт вниз. В [fw.h:4511–4528](https://github.com/torvalds/linux/blob/c912c0c963de8cfd561de2f7711a06eb3a623f6c/drivers/net/wireless/realtek/rtw89/fw.h#L4511-L4528) определён набор элементов BB, Radio A/B, NCTL, слежения за мощностью и лимитов для двух диапазонов, с исключением TX shape. В `rtw8852a.c` также указан INTL_TRANSITION. Переход на -1 требует согласовать обработку элементов и резервные таблицы с этой ревизией. Смешивать стратегии автоматически опасно.
- Совместимость с CV конкретной карты не проверялась. Совпадение хеша подтверждает полученные байты. Оно не подтверждает успешную загрузку. Версия драйвера Windows не указывает версию прошивки rtw89.

## Лицензии, подпись, нерешённые вопросы

- Код исследованных файлов Linux A помечен `GPL-2.0 OR BSD-3-Clause`. Сохранять авторство Realtek и вести список заимствований с SHA и выбранной лицензией для каждого файла. Для GPL-2.0-only радио подготовить соответствующие исходники, изменения и скрипты сборки по [GPLv2](https://spdx.org/licenses/GPL-2.0-only.html). См. [LICENSE](../../LICENSE), [CREDITS](../CREDITS.md). winawdl radio и devourer — GPLv2, прокси и контракт pipe — MIT, отдельный awdld — GPL-3.0-or-later.
- [Условия Realtek](https://gitlab.com/kernel-firmware/linux-firmware/-/blob/a1ebb5ad7eae3caca60b8b3db5792cf43339ba58/LICENSES/LICENCE.rtlwifi_firmware.txt) допускают распространение неизменённого бинарного файла с уведомлением и отказом от гарантий. Запрещены обратная разработка, декомпиляция, дизассемблирование и использование имён для продвижения без согласия. Патентная лицензия отдельно ограничивает сочетания с ОС. Покрытие Windows не установлено. До распространения проверить правовые основания использования и поставки на Windows, включая загрузку при установке. Наличие 8922A в проекте этот вопрос не решает.
- Подпись установщика и доверие к пакету PnP независимы. Изменение INF требует пересоздания CAT и проверки новой подписи. Текущий механизм меняет машинные хранилища доверия. Его приемлемость на указанной сборке Windows неизвестна. [Подробности и критерии отказа](HARDWARE_VALIDATION.md).
- Ключевые открытые вопросы — точный OEM-пакет, ранг INF, выбор одного экземпляра, соответствие BAR2, поддержка DMA с действующими защитами, обязательные обращения к PCI config, фактические CV/RFE, пределы мощности и SAR для Lenovo, BLE и надёжность возврата после ошибки. До их проверки **нет основания активировать профиль**.
