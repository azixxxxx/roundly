# Roundly: план разработки и open-source релиза (GNU GPL v3.0)

Документ объединяет результаты архитектурно-релизного аудита, перевод проекта в полный Open Source (**GNU GPL v3.0**) и фактическое состояние репозитория.

## Текущий статус и подтверждённые факты

- Этап **M1 («Ядро и MSIX-блокеры»)** выполнен и проверен:
  - Реализованы `Hello`/`Detach`/`LogBatch`, `roundly_log` + `MiniDumpWriteDump`, прямой путь TAP в MSIX, `|pid=<daemon>`, авто-откат TAP при падении демона, строгая проверка `TransferSurfaceHandle` (D7), `DEVICE_REMOVED`/`RESET` (`exit 3`), флаги безопасности `/guard:cf`/`/CETCOMPAT`/`/HIGHENTROPYVA`, `MinVersion="10.0.26100.0"`, `en-US` первым языком, `.appxsym`.
- Этап **M2 («Совместимость и профили Windows 11»)** выполнен и проверен:
  - Реализованы [profile_loader.cpp](../src/daemon/profile_loader.cpp), загрузка [win11_profiles.json](../profiles/win11_profiles.json), `SetSelectorProfile`, `RoleHealth`, режим наблюдения на неизвестных сборках, детект `ExplorerPatcher` и `StartAllBack` (D16), атрибуция сбоев через журнал `Application`/1000 (`RoundlyTAP*`).
  - Сборка `build_all.ps1 -RunTests`: `0` предупреждений в WinUI 3, `ALL RENDER TESTS PASSED` (`avgGpuMs=0.6315 ms`), `267/267` TAP-тестов, `300/300` daemon-тестов.
  - ABI-контракт `Roundly.Settings.exe --verify-structs`: `14/14` структур совпадают по байтам.
  - Автопроверки: `roundlyd.exe --self-check` (exit `0`), `roundly_render.exe --self-test` (`gpu=0.214 ms`, exit `0`).
  - Упаковка: `Roundly_x64.msix` (`66463033` байт, `0` `.pdb` в layout) + `Roundly_x64.appxsym` (`18795123` байт, `5` PDB).
- Базовая версия фиксируется в едином файле [VERSION](../VERSION) (`1.0.0.0`).
- Подтверждённые факты окружения:
  - В NuGet `Microsoft.WindowsAppSDK.Runtime 2.7.2` имя framework-пакета: `Microsoft.WindowsAppRuntime.2`, издатель `CN=Microsoft Corporation, O=Microsoft Corporation, L=Redmond, S=Washington, C=US`, целевая версия NuGet `2.7.2.0` (локально установлен `2.7.0.0`).
  - Локально установлен MSVC BuildTools `Hostx64\x64` (`14.44.35207`); кросс-скрипт `vcvarsamd64_arm64.bat` на рабочей машине не установлен (для сборки ARM64 требуется доустановка компонента ARM64 BuildTools или CI на `windows-2025` / `windows-11-arm`).
  - Живое внедрение в `explorer.exe` намеренно не выполнялось на машине разработки, так как активен сторонний модификатор `TranslucentTB`.
- Модель распространения и лицензирования:
  - Открытая лицензия: **GNU General Public License v3.0 (GPL-3.0)** ([LICENSE](../LICENSE)).
  - Каналы распространения v1.0: **GitHub Releases**, **winget** и **бесплатный Microsoft Store** (индивидуальная регистрация разработчика в Microsoft Store бесплатна, для бесплатного приложения отсутствуют выплаты, налоговые и банковские блокеры).

---

## 1. Объём релиза: v1.0 против v1.1

| Область | v1.0 (Open Source: GitHub Releases + winget + бесплатный Store) | v1.1 |
|---|---|---|
| Упаковка и MSIX | Путь TAP-DLL видим `explorer.exe` без виртуализации; `Identity` (dev/Store); `en-US` первым языком; `MinVersion=10.0.26100.0`; `x64+ARM64` portable ZIP, `.msix`/`.msixbundle` и `.appxsym` | - |
| Жизненный цикл TAP | Отслеживание смерти демона в TAP с авто-откатом меньше 1 с; версионно-независимые `Hello`/`Detach`/`Ping` | Безопасная самовыгрузка DLL (`FreeLibraryAndExitThread`) |
| Совместимость Win11 | Загрузка `win11_profiles.json` в демоне и передача таблицы в TAP; режим наблюдения и `RoleHealth` на неизвестных билдах; детект `ExplorerPatcher` и `StartAllBack` | Онлайн-обновление профилей |
| Мультимонитор | Разделение дерева XAML по панелям задач (`TaskbarInstance`); стекло и регион на всех `Shell_SecondaryTrayWnd`; N конвейеров в одном `roundly_render.exe` | Независимые пресеты на каждый монитор |
| Обои и темы | Горячая перезагрузка: ручная смена, слайдшоу, Spotlight, разные обои на мониторах, кроссфейд, хранение полосы под панелью (~2.3 MB) | - |
| Плавность и GPU | Постоянное дерево `Composition` без пересоздания; `ImplicitAnimationCollection`; hover-блик через `ExpressionAnimation`; авто-тир для слабых iGPU; обработка `DEVICE_REMOVED`/`RESET` | Линза-рефракция под курсором в D3D |
| T3 (WGC live capture) | Скрыть из пользовательского UI в v1.0 (требует `graphicsCaptureWithoutBorder` и отдельной политики конфиденциальности) | Вернуть с `graphicsCaptureWithoutBorder` и явным согласием |
| Диагностика | Единый ротируемый `roundly_log`, `MiniDumpWriteDump` для демона и рендера, `LogBatch` от TAP, экспорт ZIP без персональных данных, подсчёт сбоев только по модулю `RoundlyTAP*` | Opt-in телеметрия |
| Продукт и открытость | Лицензия GNU GPL v3.0 без платных ограничений и триала; локализация `en-US`/`ru-RU` (Settings + трей); онбординг конфликтов | Импорт/экспорт пресетов, доп. темы |
| Выпуск и CI | Сборка в GitHub Actions CI, релизы GitHub + `winget`, прогон WACK на x64 и ARM64, бесплатная публикация в Store, подпись OSS через SignPath Foundation, регламент Patch Tuesday | Публичные бета-каналы |

---

## 2. Реестр дефектов, выявленных аудитом (D1-D19)

| # | Где | Суть дефекта | Риск / влияние | Этап / статус |
|---|---|---|---|---|
| D1 | [main.cpp](../src/daemon/main.cpp), [watchdog.cpp](../src/daemon/watchdog.cpp) | Staging в виртуализированный `%LOCALAPPDATA%\Roundly\stage`; версия захардкожена `L"1.0.0"` | В MSIX путь виртуализируется в `LocalCache`, `explorer.exe` не находит DLL и `InitializeXamlDiagnosticsEx` падает | M1 (исправлено) |
| D2 | [tap_site.cpp](../src/tap/tap_site.cpp) | Элементы всех панелей лежат в общих коллекциях без группировки по `HWND` | При 2+ мониторах кнопки и рамки смешиваются | M3 |
| D3 | [tap_site.cpp](../src/tap/tap_site.cpp) | Нативный фон гасится на всех панелях, но регион и стекло ставятся только на primary | Вторичные панели становятся пустыми и прозрачными | M3 |
| D4 | [tap_site.cpp](../src/tap/tap_site.cpp) | При каждом refresh заново создаются `ContainerVisual`/`SpriteVisual`/`HostBackdropBrush` | Мерцание, невозможность плавных анимаций, лишние аллокации в `explorer.exe` | M4 |
| D5 | [tap_site.cpp](../src/tap/tap_site.cpp) | TAP не отслеживает завершение процесса демона | При падении демона или удалении пакета панель остаётся в стиле без управления | M1 (исправлено) |
| D6 | [tap_site.cpp](../src/tap/tap_site.cpp), [roundly_ipc.h](../src/shared/roundly_ipc.h) | Строгая проверка `hdr.version == kProtocolVersion` для всех сообщений | При обновлении новый демон не может отправить `Detach` старому TAP; конфликт на `kTapPipeName` | M1 (исправлено) |
| D7 | [tap_site.cpp](../src/tap/tap_site.cpp) | `TransferSurfaceHandle` допускает `reserved == 0` и делает `CloseHandle` без валидации | Другой процесс того же пользователя может закрыть чужой handle в `explorer.exe` | M1 (исправлено) |
| D8 | [render_worker_main.cpp](../src/render/render_worker_main.cpp), [AppxManifest.xml](../packaging/AppxManifest.xml) | T3 WGC запрашивает borderless capture без capability в манифесте | Жёлтая рамка/отказ захвата и дополнительные требования privacy policy | v1.1 (скрыть в M5) |
| D9 | [glass_renderer.cpp](../src/render/glass_renderer.cpp) | Не обрабатываются `DXGI_ERROR_DEVICE_REMOVED` / `DEVICE_RESET` | После TDR драйвера рендер остаётся жив и рисует пустоту | M1 (исправлено) |
| D10 | [render_worker_main.cpp](../src/render/render_worker_main.cpp), [state_engine.cpp](../src/daemon/state_engine.cpp) | Обои перечитываются только при смене монитора или края | Смена обоев, тема и слайдшоу не обновляют фон стекла | M3 |
| D11 | [wallpaper_baker.cpp](../src/render/wallpaper_baker.cpp) | Хранится полная текстура обоев до `4096x4096` BGRA | Лишний расход VRAM (до ~64 MB на монитор) на слабых iGPU | M3 |
| D12 | [AppxManifest.xml](../packaging/AppxManifest.xml) | `MinVersion="10.0.22621.0"` при профилях от `26100` | Установка на неподдерживаемых Win11 22H2/23H2 | M1 (исправлено) |
| D13 | [AppxManifest.xml](../packaging/AppxManifest.xml) | Первым стоит `ru-RU`, текст описания захардкожен по-русски | Русский по умолчанию на глобальном рынке | M1 + M5 |
| D14 | [AppxManifest.xml](../packaging/AppxManifest.xml) | Плейсхолдеры `Name="Roundly.TaskbarGlass"`, `Publisher="CN=Roundly"` | Отклонение пакета при загрузке в бесплатный Store без боевых Identity/Publisher | M6 |
| D15 | [Roundly.Settings.csproj](../src/settings/Roundly.Settings.csproj), [AppxManifest.xml](../packaging/AppxManifest.xml) | Зависимость `Microsoft.WindowsAppRuntime.2`: NuGet 2.7.2 требует `2.7.2.0` (локально `2.7.0.0`) | Перед релизным MSIX выставить `2.7.2.0` после проверки на целевой ВМ | M1 + M6 |
| D16 | [watchdog.cpp](../src/daemon/watchdog.cpp) | Проверяются только `ExplorerTAP.dll`, `windhawk`, `taskbar-styler` | Не детектируются `ExplorerPatcher` и `StartAllBack` | M2 (исправлено) |
| D17 | `StoreLicenseService.cs` (удалён) | Статус платной лицензии `$4.99` и триала только в UI, без нужды в OSS | Закрыт: платный гейтинг и триал полностью удалены при переходе в Open Source (GPL-3.0) | Закрыт (OSS) |
| D18 | [main.cpp](../src/daemon/main.cpp), [src/settings](../src/settings) | UI и меню трея полностью на русском без MRT `.resw` и `.rc` | Отсутствует поддержка `en-US` | M5 |
| D19 | [render_worker_main.cpp](../src/render/render_worker_main.cpp) | Во время обслуживания pipe-клиента WGC-события не обрабатываются | Актуально только при включении T3 в v1.1 | v1.1 |

---

## 3. Архитектурные решения по пробелам

1. **Профили [win11_profiles.json](../profiles/win11_profiles.json) (M2, реализовано).** JSON парсится только в `roundlyd.exe` чистым C++17 парсером, выбор профиля идёт по `build + UBR`. В TAP уходит готовый POD `RoundlySelectorProfile` (`SetSelectorProfile`, `11644` B). На сборках выше максимальной известной TAP запускается в режиме наблюдения: классифицирует дерево и шлёт `RoleHealth`; стиль включается только при наличии всех критичных узлов.
2. **Мультимонитор, постоянное дерево и hover-блик (M3-M4).** В TAP элементы разделяются по `HWND` корневой панели задач (`IDesktopWindowXamlSourceNative::get_WindowHandle` -> `GetAncestor(GA_ROOT)` -> `TaskbarInstance`). Постоянная иерархия `Container(clip) -> Backdrop -> Tint -> Highlight` обновляет размеры и геометрию без пересоздания, через `ImplicitAnimationCollection` (200 ms, отключается при reduce motion и battery saver). Hover-блик строится в compositor через `GetPointerPositionPropertySet` + `ExpressionAnimation` только между `PointerEntered`/`PointerExited` (с fallback на `PointerMoved` в рамках панели).
3. **Один `roundly_render.exe` на N мониторов (M3).** Одно D3D11-устройство и N `MonitorPipeline`, индексируемых по `szDevice` + `MONITORINFOEXW::rcMonitor` (сопоставление с `IDesktopWallpaper::GetMonitorRECT`, не по числовому индексу). В VRAM хранится только полоса под панелью плюс запас на блюр (~2.3 MB вместо ~64 MB). На старте выполняется мини-бенч из 3 кадров; при WARP, >2.0 ms на монитор или экономии батареи включается `T1_CompositionLive`.
4. **Горячая перезагрузка обоев и слайдшоу (M3).** Событийное ожидание в `WaitForMultipleObjects`: сообщение `WallpaperChanged` от демона (`WM_SETTINGCHANGE`), `RegNotifyChangeKeyValue` по веткам `Desktop`/`Wallpapers` и `ReadDirectoryChangesW` по `%APPDATA%\Microsoft\Windows\Themes` с debounce 300 ms и проверкой подписи файла `path+size+mtime`. Смена подложки идёт атомарно через кроссфейд 300 ms, далее 0 FPS в простое.
5. **Логи, дампы падений и диагностика (M1, M2, M5).** Статическая библиотека [roundly_log.h](../src/shared/roundly_log.h) / [roundly_log.cpp](../src/shared/roundly_log.cpp) (ротация 5 x 1 MB, кольцевой буфер с фоновым потоком). В `RoundlyTAP.dll` файлового ввода-вывода и глобальных фильтров исключений нет: логи уходят в демон через `LogBatch`. Демон и рендер ставят `SetUnhandledExceptionFilter` + `MiniDumpWriteDump`, хранят до 5 дампов. Safe mode увеличивается только при подтверждении сбоя `RoundlyTAP*` в журнале Application/1000. Экспорт диагностики в Settings собирает ZIP (дампы включаются только по отдельному чекбоксу пользователя).
6. **Локализация и open-source атрибуция (M5).** MRT Core `.resw` (`en-US` и `ru-RU`, `x:Uid`, `ResourceLoader`) и `STRINGTABLE` в ресурсах демона. Все функции доступны бесплатно и без ограничений по GNU GPL v3.0.

---

## 4. Последовательный план работ (M0-M6)

### M0. Базовая фиксация и open-source публикация (выполняется)
- **Файлы:** `.gitignore`, `LICENSE`, `README.md`, `VERSION`, `docs/RELEASE_PLAN.md`, весь исходный код проекта.
- **DoD:** первый чистый коммит на ветке `main` и публикация `https://github.com/azixxxxx/roundly`.

### M1. Ядро и MSIX-блокеры (выполнен и проверен)
- **Сделано:** `Hello`/`Detach`/`LogBatch`, `roundly_log` + `MiniDumpWriteDump`, прямой путь TAP в MSIX, `|pid=<daemon>`, авто-откат TAP при падении демона, строгая проверка `TransferSurfaceHandle` (D7), `DEVICE_REMOVED`/`RESET` (`exit 3`), флаги безопасности `/guard:cf`/`/CETCOMPAT`/`/HIGHENTROPYVA`, `MinVersion="10.0.26100.0"`, `en-US` первым языком, `.appxsym`.

### M2. Совместимость и профили (выполнен и проверен)
- **Сделано:** `profile_loader.{h,cpp}`, загрузка всех 4 профилей из [win11_profiles.json](../profiles/win11_profiles.json), граничные тесты сборок, режим наблюдения + `RoleHealth` на неизвестных сборках, детект `ExplorerPatcher` и `StartAllBack` (D16), атрибуция сбоев Event Log `Application`/1000 (`RoundlyTAP*`), расширение ABI-контракта до `14/14` структур.

### M3. Мультимонитор и горячие обои (следующий этап)
- **Файлы:** [tap_site.cpp](../src/tap/tap_site.cpp), [wallpaper_baker.h](../src/render/wallpaper_baker.h), [wallpaper_baker.cpp](../src/render/wallpaper_baker.cpp), [render_worker_main.cpp](../src/render/render_worker_main.cpp), [main.cpp](../src/daemon/main.cpp).
- **DoD:** корректный стиль на `Shell_TrayWnd` и всех `Shell_SecondaryTrayWnd` с разным DPI и разными обоями; полоса под панелью (~2.3 MB VRAM); мгновенное обновление при смене обоев, теме и слайдшоу (<1 с); простой CPU render `0.0%` по WPR 60 с.
- **Команды проверки:** unit-тесты маппинга мониторов и подписи обоев, `wpr -start CPU` / `wpr -stop`.

### M4. Плавность и производительность
- **Файлы:** [tap_site.cpp](../src/tap/tap_site.cpp), [glass_renderer.cpp](../src/render/glass_renderer.cpp), `scripts/perf_gate.ps1`.
- **DoD:** постоянное дерево без мерцания, `ImplicitAnimationCollection`, hover-блик с <1% UI CPU explorer, прибавка в простое <0.1% CPU, 0 пропусков кадров по `PresentMon`, авто-тир T1 на слабых iGPU.
- **Команды проверки:** `scripts\perf_gate.ps1`, `PresentMon --process_name dwm.exe --timed 30`.

### M5. Продуктовый слой (Open Source)
- **Файлы:** `src/settings/Strings/{en-US,ru-RU}/Resources.resw`, `src/daemon/roundlyd.rc`, UI экспорта диагностики, онбординг конфликтов, скрытие T3 в UI, `tests/settings_tests`.
- **DoD:** полные локали `en-US` и `ru-RU`, 0 захардкоженной кириллицы в UI XAML/CS; валидный ZIP диагностики без скрытого включения дампов.
- **Команды проверки:** `dotnet test tests\settings_tests`, `makepri dump`.

### M6. Публикация (GitHub Releases + winget + бесплатный Microsoft Store)
- **Файлы:** `.github/workflows/build.yml`, [AppxManifest.xml](../packaging/AppxManifest.xml) (Identity и Publisher для Store), манифесты `winget`, конфиг SignPath Foundation (после первого публичного релиза), `docs/RUNBOOK_PATCH_TUESDAY.md`.
- **DoD:** CI-сборка `x64 + ARM64`, portable ZIP + `.msix`/`.msixbundle` + `.appxsym` с SHA-256 на GitHub Releases, пакет `winget`, прохождение `WACK` (`OVERALL_RESULT="PASSED"`) и публикация бесплатного пакета в Microsoft Store.
- **Команды проверки:** `appcert.exe test -appxpackagepath ... -reportoutputpath wack.xml`.

---

## 5. Ключевые риски и меры снижения

| Риск | Оценка | Меры |
|---|---|---|
| Сертификация Store (инъекция в `explorer.exe`) | Средняя / критичная | Прецедент `TranslucentTB`, прозрачные Notes for certification (сброс через трей, отсутствие прав администратора и изменения системных файлов, safe mode) |
| Падение WACK или отказ `runFullTrust` | Средняя / средняя | Флаги `/guard:cf`/`/CETCOMPAT`, проверка framework dependency `2.7.2.0`, ранние прогоны WACK |
| Ломка XAML-дерева после обновлений Windows 11 | Высокая / критичная | Загрузка `win11_profiles.json` + режим наблюдения `RoleHealth` + watchdog + тест Insider Release Preview и регламент Patch Tuesday |
| Обновление пакета при загруженном TAP | Высокая / высокая | Версионно-независимый `Detach` + слежение за PID демона с авто-откатом |
| SmartScreen для portable/ZIP-релизов на GitHub | Средняя / средняя | Бесплатный Microsoft Store снимает SmartScreen сразу; для GitHub-артефактов после первого публичного релиза подать заявку в SignPath Foundation |
| Отсутствие ARM64-железа для теста | Средняя / высокая | CI-сборка ARM64 и тест на ARM64-устройстве/ВМ до заявления 26H1 |

---

## 6. Открытые вопросы

1. Есть ли устройство или облачная ВМ `ARM64` (Snapdragon X / X2) для натурного теста пакета до публикации релизных ARM64-артефактов?
