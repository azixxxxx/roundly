# Roundly: план разработки и релиза `1.3.0.0` (GPL-3.0 / GitHub Releases + winget)

> **Примечание об истории документа:** этапы M0-M6 велись по open-source черновику; начиная с `1.1.0.0` проект развивается под свободной лицензией **GNU GPL v3.0** с публичной дистрибуцией через **GitHub Releases** и **winget** (проприетарный коммерческий выпуск отменён). Актуальная версия в едином файле [VERSION](../VERSION): **`1.3.0.0`**.

Документ сохраняет фактический журнал разработки этапов M0-M6 и актуальную архитектуру релиза **`1.3.0.0`**.

## Текущий статус (`1.3.0.0`) и подтверждённые факты

- **Единая версия `1.3.0.0`:** синхронизирована между [VERSION](../VERSION), [CMakeLists.txt](../CMakeLists.txt), [AppxManifest.xml](../packaging/AppxManifest.xml), скриптами упаковки и документацией.
- **Продуктовый срез `1.3.0.0`:**
  - **4 чистых материала:** `Liquid Glass` (`0..100%` Frost, линейная пирамида размытия, физическое преломление кромки), `Frosted` (WinUI Acrylic), `Mica` и `Solid`.
  - **4 нативные формы:** `Islands` (Пуск, Приложения, Система), `Floating Bar` (объединённая плавающая капсула), `Circles` (отдельные круглые элементы + капсула трея) и `Docked` (классическая полоса). Устаревший режим Compact Dock полностью удалён.
  - **Безопасный предпросмотр без установки (`roundlyd.exe --try`):** работа строго в памяти без записи `config.json`, без изменения реестра автозапуска и с мгновенным восстановлением штатной панели задач при выходе.
  - **Защита Safe Mode:** сторожевой механизм с атрибуцией сбоев по журналу Windows `Application` / Event ID `1000` (`RoundlyTAP*`), LIFO-откат `PropertyRollbackJournal` при завершении демона и сканер конфликтов.
  - **Поддержка живых обоев (borderless WGC):** автоматическое определение движков живых обоев (Rastra, Wallpaper Engine, Lively Wallpaper) и строго локальное сэмплирование полосы под панелью задач в видеопамяти GPU через `Windows.Graphics.Capture` с правом `uap11:Capability Name="graphicsCaptureWithoutBorder"` (без жёлтой рамки Windows, без записи на диск, без сетевой передачи, отключается через Паузу или режим рендера Balanced/Battery Saver на странице App, с авто-паузой в полноэкранных приложениях/играх).
  - **Полный отказ от телеметрии и сетевых запросов:** 100% локальная работа офлайн в полном соответствии с [PRIVACY.md](../PRIVACY.md).
- **Упаковка, CI и гейты качества `1.3.0.0`:**
  - CI ([`.github/workflows/ci.yml`](../.github/workflows/ci.yml)) проверяет все 6 тестовых наборов (`roundly_contracts_tests`, `roundly_daemon_tests`, `roundly_durability_tests`, `roundly_tap_tests`, `roundly_render_tests`, `Roundly.Settings.Tests`), права `AppxManifest.xml` (`runFullTrust` и `graphicsCaptureWithoutBorder`), состав portable ZIP и `SHA256SUMS.txt`.
  - Автоматический 60/120 Hz CV-гейт анимаций ([capture_motion_gate.ps1](../scripts/capture_motion_gate.ps1) + [analyze_motion_gate.py](../scripts/analyze_motion_gate.py)) проверяет отсутствие гильотинных срезов (`maxGuillotineFrames = 0`), задержку «голых» иконок (`maxNakedIconMs <= 33 ms`), недопустимость полного исчезновения приложений при закрытии (`slotDropToZero`), а также античит-проверку `INVALID_SCENARIO` (код выхода `3`).
  - Гейт производительности ([perf_gate.ps1](../scripts/perf_gate.ps1)) включает `roundly_durability_tests.exe` и целевые ориентиры GA (`GPU < 0.28 ms`, `Render WS < 45 MB` advisory/gate, `Static Idle == 0.000%`).
- **Подтверждённые факты окружения:**
  - В NuGet `Microsoft.WindowsAppSDK.Runtime 2.7.2` имя framework-пакета: `Microsoft.WindowsAppRuntime.2`, издатель `CN=Microsoft Corporation, O=Microsoft Corporation, L=Redmond, S=Washington, C=US`, минимальная версия `2.7.2.0`.
  - Целевая архитектура выпуска: `x64`. Кросс-сборка `ARM64` перенесена на этап после аппаратной проверки на ARM64-устройстве/ВМ.
- **Актуальная модель распространения и лицензирования (`v1.3.0.0`):**
  - Свободная лицензия: **GNU GPL v3.0** ([LICENSE](../LICENSE)).
  - Каналы дистрибуции: **GitHub Releases** (публичный репозиторий, portable `.zip`, `.msix`, `.appxsym`, `SHA256SUMS.txt`) и **winget** (`azixxxxx.Roundly`).

---

## 1. Объём релиза: `v1.3.0.0` (GPL-3.0, GitHub Releases + winget)

| Область | Актуальная архитектура (`1.3.0.0`, x64) | Следующие итерации |
|---|---|---|
| Упаковка и дистрибуция | Portable x64 ZIP (`0` PDB, верификация состава и `SHA256SUMS.txt`), единая версия `VERSION` (`1.3.0.0`), GitHub Actions CI и `.msix`/`.appxsym` с `uap11:graphicsCaptureWithoutBorder` | ARM64 после аппаратной проверки |
| Жизненный цикл TAP | Отслеживание смерти демона в TAP с авто-откатом меньше 1 с; версионно-независимые `Hello`/`Detach`/`Ping`; безопасный режим `roundlyd.exe --try` | Безопасная самовыгрузка DLL (`FreeLibraryAndExitThread`) |
| Совместимость Win11 | Локальная загрузка `win11_profiles.json` в демоне и передача таблицы в TAP; режим наблюдения и `RoleHealth` на неизвестных билдах; детект `ExplorerPatcher`, `StartAllBack`, `TranslucentTB`, `Windhawk` | Поддержка будущих сборок Windows 11 через релизы профилей |
| Мультимонитор | Разделение дерева XAML по панелям задач (`TaskbarInstance`); стекло и регион на всех `Shell_SecondaryTrayWnd`; N конвейеров в одном `roundly_render.exe` | Независимые пресеты на каждый монитор |
| Обои и живые обои | Горячая перезагрузка статических обоев (ручная смена, слайдшоу, Spotlight, кроссфейд, `<= 4 MB` VRAM) + локальный borderless WGC-сэмплинг полосы для живых обоев (Rastra, Wallpaper Engine, Lively) с авто-паузой в полноэкранном режиме | Оптимизация мультимониторного WGC |
| Плавность и GPU | Постоянное дерево `Composition` без пересоздания; координированные переходы (`Fluid` / `Calm` / `Instant`); 3-кадровый GPU мини-бенч и авто-тир; обработка `DEVICE_REMOVED`/`RESET`; 60/120 Hz CV-гейт анимаций | Дальнейшее снижение пикового GPU-времени на слабых iGPU |
| Диагностика и приватность | 100% офлайн, нулевая телеметрия; ротируемый `roundly_log`, `MiniDumpWriteDump` для демона и рендера, `LogBatch` от TAP, ручной экспорт ZIP без персональных путей и без дампов по умолчанию, атрибуция сбоев по `RoundlyTAP*` | Улучшение локальной диагностики в UI |
| Продукт и локализация | Свободное ПО (GNU GPL v3.0); локализация `en-US`/`ru-RU` (Settings + трей); онбординг конфликтов; 4 материала (`Liquid Glass`, `Frosted`, `Mica`, `Solid`) x 4 формы (`Islands`, `Floating Bar`, `Circles`, `Docked`) | Импорт/экспорт локальных пресетов |
| Выпуск и CI | Публичная сборка в GitHub Actions CI с 6 тестовыми наборами, GitHub Releases по тегам `v1.3.0.0`, winget-манифест, прогон WACK на x64 при публикации MSIX, регламент Patch Tuesday | Автоматизация публикации релизов |

---

## 2. Реестр дефектов, выявленных аудитом (D1-D19)

| # | Где | Суть дефекта | Риск / влияние | Этап / статус |
|---|---|---|---|---|
| D1 | [main.cpp](../src/daemon/main.cpp), [watchdog.cpp](../src/daemon/watchdog.cpp) | Staging в виртуализированный `%LOCALAPPDATA%\Roundly\stage`; захардкоженная версия | В MSIX путь виртуализируется в `LocalCache`, `explorer.exe` не находит DLL | M1 (исправлено) |
| D2 | [tap_site.cpp](../src/tap/tap_site.cpp) | Элементы всех панелей лежат в общих коллекциях без группировки по `HWND` | При 2+ мониторах кнопки и рамки смешиваются | M3 (исправлено) |
| D3 | [tap_site.cpp](../src/tap/tap_site.cpp) | Нативный фон гасится на всех панелях, но регион и стекло ставятся только на primary | Вторичные панели становятся пустыми | M3 (исправлено) |
| D4 | [tap_site.cpp](../src/tap/tap_site.cpp), [composition_tree.cpp](../src/tap/composition_tree.cpp) | При каждом refresh заново создаются `ContainerVisual`/`SpriteVisual`/`HostBackdropBrush` | Мерцание и лишние аллокации в `explorer.exe` | M4 (исправлено) |
| D5 | [tap_site.cpp](../src/tap/tap_site.cpp) | TAP не отслеживает завершение процесса демона | При падении демона панель остаётся в стиле без управления | M1 (исправлено) |
| D6 | [tap_site.cpp](../src/tap/tap_site.cpp), [roundly_ipc.h](../src/shared/roundly_ipc.h) | Строгая проверка `hdr.version == kProtocolVersion` для всех сообщений | При обновлении новый демон не может отправить `Detach` старому TAP | M1 (исправлено) |
| D7 | [tap_site.cpp](../src/tap/tap_site.cpp) | `TransferSurfaceHandle` допускает `reserved == 0` и делает `CloseHandle` без валидации | Другой процесс пользователя может закрыть чужой handle в `explorer.exe` | M1 (исправлено) |
| D8 | [render_worker_main.cpp](../src/render/render_worker_main.cpp), [AppxManifest.xml](../packaging/AppxManifest.xml) | WGC запрашивал borderless capture без capability в манифесте и без раскрытия в политике конфиденциальности | Жёлтая рамка захвата / отказ WGC в MSIX | `1.3.0.0` (исправлено: добавлено `uap11:graphicsCaptureWithoutBorder` и раскрытие в `PRIVACY.md` / `STORE_NOTES.md`) |
| D9 | [glass_renderer.cpp](../src/render/glass_renderer.cpp) | Не обрабатываются `DXGI_ERROR_DEVICE_REMOVED` / `DEVICE_RESET` | После TDR драйвера рендер рисует пустоту | M1 (исправлено) |
| D10 | [render_worker_main.cpp](../src/render/render_worker_main.cpp), [state_engine.cpp](../src/daemon/state_engine.cpp) | Обои перечитываются только при смене монитора или края | Смена обоев и слайдшоу не обновляют фон стекла | M3 (исправлено) |
| D11 | [wallpaper_baker.cpp](../src/render/wallpaper_baker.cpp) | Хранится полная текстура обоев до `4096x4096` BGRA | Лишний расход VRAM на слабых iGPU | M3 (исправлено) |
| D12 | [AppxManifest.xml](../packaging/AppxManifest.xml) | `MinVersion="10.0.22621.0"` при профилях от `26100` | Установка на неподдерживаемых Win11 22H2/23H2 | M1 (исправлено) |
| D13 | [AppxManifest.xml](../packaging/AppxManifest.xml), [Strings](../src/settings/Strings) | Первым стоит `ru-RU`, текст описания захардкожен по-русски | Русский по умолчанию на глобальном рынке | M1 + M5 (исправлено) |
| D14 | [AppxManifest.xml](../packaging/AppxManifest.xml) | Плейсхолдеры `Name="Roundly.TaskbarGlass"`, `Publisher="CN=Roundly"` | Для Store подставляются боевые параметры через `build_msix.ps1` | M6 / Store |
| D15 | [Roundly.Settings.csproj](../src/settings/Roundly.Settings.csproj), [AppxManifest.xml](../packaging/AppxManifest.xml) | Зависимость `Microsoft.WindowsAppRuntime.2` должна строго соответствовать `2.7.2.0` | Рассинхрон runtime в MSIX | M6 (исправлено, проверяется в `build_msix.ps1` и тестах) |
| D16 | [watchdog.cpp](../src/daemon/watchdog.cpp) | Проверяются только `ExplorerTAP.dll`, `windhawk`, `taskbar-styler` | Не детектируются `ExplorerPatcher` и `StartAllBack` | M2 (исправлено) |
| D17 | `StoreLicenseService.cs` (удалён) | Исторический черновик гейтинга; удалён с возвратом к GPL-3.0 | Закрыт | M2 (закрыт) |
| D18 | [main.cpp](../src/daemon/main.cpp), [src/settings](../src/settings) | UI и меню трея без MRT `.resw` и `.rc` | Отсутствует поддержка `en-US` | M5 (исправлено) |
| D19 | [render_worker_main.cpp](../src/render/render_worker_main.cpp) | Обработка событий WGC параллельно с pipe-клиентом | Актуально для живых обоев | `1.3.0.0` (учтено в цикле воркера) |

---

## 3. Архитектурные решения

1. **Локальные профили [win11_profiles.json](../profiles/win11_profiles.json).** JSON парсится только локально в `roundlyd.exe`, выбор профиля идёт по `build + UBR`. В TAP уходит готовый POD `RoundlySelectorProfile`. На сборках выше максимальной известной TAP запускается в режиме наблюдения (`win11-unknown-observe`), классифицирует дерево и шлёт `RoleHealth`; стиль включается только при наличии всех критичных узлов.
2. **Мультимонитор и постоянное дерево Composition.** В TAP элементы разделяются по корню XAML и `HWND` корневой панели задач (`Shell_TrayWnd` и `Shell_SecondaryTrayWnd`). Постоянная иерархия [PersistentGlassVisualTree](../src/tap/composition_tree.h) обновляет размеры и геометрию без пересоздания визуалов (`creation_count == 1`).
3. **Один `roundly_render.exe` на N мониторов.** Одно D3D11-устройство и N `MonitorPipeline`. Для статических обоев в VRAM хранится только полоса под панелью плюс запас на блюр (`<= 4 MB` VRAM). Для живых обоев (Rastra, Wallpaper Engine, Lively) используется локальный in-GPU WGC-сэмплинг полосы с `graphicsCaptureWithoutBorder`, без записи на диск и с авто-паузой в полноэкранном режиме.
4. **Горячая перезагрузка обоев и слайдшоу.** Событийное ожидание без таймерного опроса: `WallpaperChanged` от демона, `RegNotifyChangeKeyValue` и `ReadDirectoryChangesW` с debounce 300 ms и кроссфейдом 300 ms, далее `0.000%` CPU в статическом простое.
5. **Логи, дампы падений, `--try` и диагностика.** Единая статическая библиотека [roundly_log.h](../src/shared/roundly_log.h) / [roundly_log.cpp](../src/shared/roundly_log.cpp) (ротация 5 x 1 MB). В `RoundlyTAP.dll` файлового ввода-вывода нет: логи уходят в демон через `LogBatch`. В режиме `roundlyd.exe --try` конфигурация и сторожевой модуль работают строго в памяти без записи на диск. Safe Mode активируется только при подтверждении сбоя `RoundlyTAP*` в журнале `Application`/1000. Экспорт диагностики в Settings собирает ZIP вручную (дампы выключены по умолчанию, пути пользователя редактируются).
6. **Локализация и лицензия.** MRT Core `.resw` (`en-US` и `ru-RU`, `x:Uid`) и `STRINGTABLE` в ресурсах демона. Лицензия: GNU GPL v3.0.

---

## 4. Исторический журнал этапов (M0-M6) и релиз `1.3.0.0`

- **M0:** первоначальный open-source черновик (исторический).
- **M1 («Ядро и MSIX-блокеры»):** `Hello`/`Detach`/`LogBatch`, `roundly_log` + `MiniDumpWriteDump`, прямой путь TAP в MSIX, `|pid=<daemon>`, авто-откат TAP при падении демона, проверка `TransferSurfaceHandle`, `DEVICE_REMOVED`/`RESET`, `/guard:cf`/`/CETCOMPAT`/`/HIGHENTROPYVA`, `MinVersion="10.0.26100.0"`, `en-US` первым языком, `.appxsym`.
- **M2 («Совместимость и профили Windows 11»):** [profile_loader.cpp](../src/daemon/profile_loader.cpp), [win11_profiles.json](../profiles/win11_profiles.json), `SetSelectorProfile`, `RoleHealth`, режим наблюдения, детект `ExplorerPatcher` и `StartAllBack`, атрибуция сбоев `Application`/1000 (`RoundlyTAP*`).
- **M3 («Мультимонитор и горячие обои»):** изоляция корней XAML и `HWND` по панелям задач, strip-crop `<= 4 MB` VRAM на полосу, горячая перезагрузка обоев (`WallpaperChanged = 16`).
- **M4 («Плавность и производительность»):** постоянное Composition-дерево, 3-кадровый GPU мини-бенч, авто-тир и `perf_gate.ps1`.
- **M5 («Продуктовый слой»):** двуязычность `en-US`/`ru-RU`, онбординг конфликтов, opt-in экспорт диагностики ZIP без персональных путей, единый `resources.pri`.
- **M6 («Публикация x64 и автоматизация релиза»):** `live_soak.ps1`, замена глобального WinEvent-хука на `RegisterShellHookWindow` (`0.0000%` idle CPU), `verify_x64_release.ps1`, `run_wack_x64.ps1`, GitHub Actions CI (`windows-2025`, `x64`), регламент [RUNBOOK_PATCH_TUESDAY.md](RUNBOOK_PATCH_TUESDAY.md) и заметки [STORE_NOTES.md](../packaging/STORE_NOTES.md).
- **Релиз `1.3.0.0` (текущий):**
  - Упрощение линейки до 4 чистых материалов (`Liquid Glass`, `Frosted`, `Mica`, `Solid`) и 4 нативных форм (`Islands`, `Floating Bar`, `Circles`, `Docked`); удаление Compact Dock.
  - Безопасный режим предпросмотра `roundlyd.exe --try`.
  - Поддержка живых обоев (Rastra, Wallpaper Engine, Lively) через локальный in-GPU WGC-сэмплинг с `uap11:Capability Name="graphicsCaptureWithoutBorder"` и явным раскрытием в [PRIVACY.md](../PRIVACY.md) и [STORE_NOTES.md](../packaging/STORE_NOTES.md).
  - Интеграция `roundly_durability_tests.exe` в CI и `perf_gate.ps1`, усиление CV-гейта анимаций (`analyze_motion_gate.py`: гильотинные срезы, задержка «голых» иконок `<= 33 ms`, защита от обнуления слотов при закрытии, античит `INVALID_SCENARIO`).
  - Синхронизация версий `1.3.0.0` во всех артефактах, проверках CI и `SHA256SUMS.txt`.

---

## 5. Ключевые риски и меры снижения

| Риск | Оценка | Меры |
|---|---|---|
| Сертификация Store (инъекция в `explorer.exe` + `graphicsCaptureWithoutBorder`) | Средняя / критичная | Прецедент `TranslucentTB`, прозрачные Notes for certification с полным раскрытием локального in-GPU WGC, отсутствие прав администратора и изменения системных файлов, `--try` и Safe Mode |
| Падение WACK или отказ `runFullTrust` / `uap11` | Средняя / средняя | Флаги `/guard:cf`/`/CETCOMPAT`, проверка `WindowsAppRuntime.2` `2.7.2.0` и XSD-валидация `uap11:graphicsCaptureWithoutBorder`, ранние прогоны WACK |
| Ломка XAML-дерева после обновлений Windows 11 | Высокая / критичная | Локальная таблица `win11_profiles.json` + режим наблюдения `RoleHealth` + watchdog + тест Insider Release Preview и регламент Patch Tuesday |
| Обновление пакета при загруженном TAP | Высокая / высокая | Версионно-независимый `Detach` + слежение за PID демона с авто-откатом |
| SmartScreen и подпись сборок | Средняя / средняя | Неподписанные бинарники сопровождаются предупреждением SmartScreen; для Store MSIX подпись добавляет Microsoft при публикации |
| Отсутствие ARM64-железа для теста | Средняя / высокая | CI-сборка ARM64 и тест на ARM64-устройстве/ВМ до заявления поддержки ARM64 |

---

## 6. Открытые вопросы

1. Целевой архитектурой для `1.3.0.0` зафиксирован `x64`; публикация `ARM64` перенесена на последующие версии после аппаратной проверки. Дистрибуция идёт через GitHub Releases и winget; при параллельной публикации в Store дополнительно требуются прогон WACK с правами администратора и боевые Partner Center `Identity`/`Publisher`.
