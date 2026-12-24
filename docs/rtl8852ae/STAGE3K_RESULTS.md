# RTL8852AE · протокол аудита 3K

**Аудит завершён. Аппаратный допуск не выдан.** См. [выводы по 3A–3J](OFFLINE_READINESS_AUDIT.md) и [реестр K1–K8](HARDWARE_INTEGRATION_GAPS.md).

Ветка `feature/rtl8852ae-support` была чистой до аудита. Проверен снимок `f973bc439a2e8d12b72bf593ecfe93c5d809c5b6`. От исходной базы `f1eb0090fb7987bf59482dd135b1b550ffd6ba40` на этом снимке изменены 42 файла в rtw89radio/experimental/rtl8852a, 28 документов в docs/rtl8852ae и один workflow rtl8852a-offline.yml. Изменений производственных исходников, INF и установщика нет. Сам 3K меняет только документацию.

## Повторные локальные проверки

Все три сборки выполнены в новых каталогах вне репозитория. Проект — `rtw89radio/experimental/rtl8852a`, CMake 4.5.1, Ninja, clang++ 23.1.8. Использованы отдельные конфигурации cmake -S/-B, затем cmake --build и ctest --test-dir с --no-tests=error и --output-on-failure.

| Конфигурация | CTest | Время CTest |
|---|---:|---:|
| Release без внешних эталонов | 21/21 | 1,08 с |
| Release с DEVOURER_SOURCE и AX_TABLE_SOURCE | 25/25 | 1,31 с |
| Debug с теми же эталонами, -Werror -fsanitize=undefined -fno-sanitize-recover=all | 25/25 | 1,50 с |

Четыре дополнительных теста — ax.devourer, ax.tables.linux, ax.rfk.linux и ax.bringup.linux. Они используют заголовки и таблицы. Ядро Linux и драйверы не запускались.

Повторно сверены SHA-256 локальных исходников с файлами на указанных ревизиях. Все 17 сравнений совпали.

- [Linux v6.18](https://github.com/torvalds/linux/tree/7d0a66e4bb9081d75c82ec4957c50034cb0ea449/drivers/net/wireless/realtek/rtw89) — core.c, core.h, pci.c, pci.h, mac.c, phy.c, fw.c, fw.h, efuse.c, rtw8852a.c, rtw8852ae.c, rtw8852a_rfk.c, rtw8852a_table.c. Отдельно проверена копия для AX_TABLE_SOURCE с SHA-256 `727a08524441ebe8bedd910681a7c6ec6e256b2dfa0f7a1360d2cdcae031ab97`.
- [devourer](https://github.com/xiaoyueRX/devourer/tree/5392cec53545c352c12bdf42880c4941c844d592/src) — PcieDmaAxDesc.h, kestrel/FrameParserKestrel.h, kestrel/MacRegAx.h, kestrel/TxDescKestrel.h.

## Дополнительные наблюдения

Временная программа вне репозитория использовала только тестовый Rig из bringup_tests.cpp. Запуск под AddressSanitizer завершился с кодом 0. Это означает, что измерения выполнены. Часть наблюдаемых результатов показывает недостающие ограничения. Они не входят в 25 тестов CTest.

| Эксперимент | Наблюдение | Оценка |
|---|---|---|
| До первого запуска занят BUSY2 | Разбор платы достигнут, тайм-аут только при discovery_off | K2, исходный idle отсутствует |
| Два последовательно вызванных start на разных объектах и одной шине без промежуточного shutdown | Оба объекта одновременно удерживают ресурс и сообщают готовность | K1, нарушена эксклюзивность в модели |
| Первое действие остановки вернуло access_failed, затем создан новый Cycle на том же MockPcie | Новый запуск успешен при сохранённом карантине прежнего владельца | K1, нет общей блокировки |
| Инвертирован один бит первого байта полезных данных искусственной секции | simulated_ready при неизменной метке происхождения | K6, проверка содержимого не связана с запуском |
| Поле страны содержит два нуля | simulated_ready при tx_allowed=false | K8, запрет передачи сохранён |
| Потеря устройства внутри RFK | Запуск отклонён, ресурс удержан в карантине | Локальная обработка потери подтверждена |

### Воспроизведение на снимке аудита

Ниже приведён исходный текст разового наблюдения. При изменении фикстур 3J необходимо перепроверить индексы. Для воспроизведения сохранить текст в отдельный временный probe.cpp и собрать только его и указанные автономные модули. В этом варианте bringup_tests.cpp включается непосредственно и не добавляется в список исходников второй раз.

```cpp
#define main stage3j_test_main
#include "bringup_tests.cpp"
#undef main

int main() {
  Rig busy;
  busy.bus.words[Reg::busy2] = 1;
  CHECK(!busy.cycle.start(busy.s));
  std::cout << "busy2_reached_board=" << (busy.cycle.trace().back().stage==Stage::board)
            << " first_idle_failure_at_close=" << (busy.cycle.failure()->point.stage==Stage::discovery_off) << '\n';
  Rig one;
  CHECK(one.cycle.start(one.s));
  Cycle second(one.bus);
  const bool concurrent = second.start(one.s);
  std::cout << "two_ready=" << concurrent << " both_hold=" <<
    (one.cycle.held() && second.held()) << '\n';
  CHECK(second.shutdown()==Error::none && one.cycle.shutdown()==Error::none);

  Rig q;
  CHECK(q.cycle.start(q.s));
  q.bus.fail_on = q.bus.log.size()+1;
  q.bus.fault = Error::access_failed;
  CHECK(q.cycle.shutdown()==Error::access_failed);
  Cycle next(q.bus);
  const bool admitted = next.start(q.s);
  std::cout << "old_quarantined=" << (q.cycle.phase()==Phase::quarantined)
            << " new_ready=" << admitted << " old_held=" << q.cycle.held() << '\n';
  CHECK(next.shutdown()==Error::none);

  Rig altered;
  altered.image[80] ^= 1;
  const bool changed = altered.cycle.start(altered.s);
  std::cout << "modified_payload_ready=" << changed << '\n';
  CHECK(altered.cycle.shutdown()==Error::none);

  Rig country;
  const bool invalid = country.cycle.start(country.s);
  std::cout << "empty_country_ready=" << invalid << " tx=" << country.cycle.tx_allowed << '\n';
  CHECK(country.cycle.shutdown()==Error::none);

  Rig partial;
  partial.replies[3].signal = axlab::rfk::Signal::lost;
  CHECK(!partial.cycle.start(partial.s));
  std::cout << "rfk_lost_hold=" << partial.cycle.held() << " quarantined="
            << (partial.cycle.phase()==Phase::quarantined) << '\n';
}
```

Команда для Clang из корня репозитория при наличии probe.cpp в текущем временном каталоге PowerShell, указанном переменной $root.

```powershell
$src = 'rtw89radio/experimental/rtl8852a'
$units = @('bringup','buffers','power','firmware','lifecycle','mailbox',
           'rings','descriptors','txwd','efuse','rfk','tables') |
  ForEach-Object { "$src/$_.cpp" }
clang++ -std=c++20 -Wall -Wextra -Wpedantic -Werror -g -fsanitize=address -fno-omit-frame-pointer "-I$src" "$root/probe.cpp" @units -o "$root/audit.exe"
if ($LASTEXITCODE -eq 0) { & "$root/audit.exe" }
```

## Границы CI и аппаратной проверки

Повторно проверен [запуск 3J №51142551587](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51142551587). В журнале [основной задачи](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51142551587/job/157941827509) записаны `ccd6a8f21f11c129e102e3369d2c97430fb9b5ed`, MSVC 19.52.37032.0 и 25/25. В [контрольной задаче](https://github.com/OleksandrBohatyrov/nekodrop/actions/runs/51142551587/job/157941826330) записаны `2bd2b3eca4a411ab3385e4006dc855ab946107e0` и 11/11. Между кодом 3J и снимком аудита различаются только документы, что проверено git diff. Новый запуск облачного CI для 3K не выполнялся. Документы не входят в фильтр путей workflow.

Служба Rust, C#, установщик, драйвер и готовый EXE не собирались и не запускались. Их анализ статический. Устройство, eFuse владельца, драйвер, сетевые параметры, хранилища сертификатов и настройки защиты Windows не затрагивались. Двусторонний AirDrop и возврат штатного Wi-Fi не проверялись.
