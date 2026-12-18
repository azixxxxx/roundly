# Roundly: план разработки и релиза (GPL-3.0 / GitHub Releases + winget)

> **Примечание об истории документа:** этапы M0–M6 велись по open-source черновику; в версии **`1.1.0.0`** проект возвращён к свободной лицензии **GNU GPL v3.0** и публичной дистрибуции через **GitHub Releases** и **winget** (проприетарный коммерческий выпуск отменён).

Документ сохраняет фактический журнал разработки этапов M0–M6 и актуальную модель распространения.

## Текущий статус и подтверждённые факты

- Этап **M1 («Ядро и MSIX-блокеры»)** выполнен и проверен:
  - Реализованы `Hello`/`Detach`/`LogBatch`, `roundly_log` + `MiniDumpWriteDump`, прямой путь TAP в MSIX, `|pid=<daemon>`, авто-откат TAP при падении демона, строгая проверка `TransferSurfaceHandle` (D7), `DEVICE_REMOVED`/`RESET` (`exit 3`), флаги безопасности `/guard:cf`/`/CETCOMPAT`/`/HIGHENTROPYVA`, `MinVersion="10.0.26100.0"`, `en-US` первым языком, `.appxsym`.
- Этап **M2 («Совместимость и профили Windows 11»)** выполнен и проверен:
  - Реализованы [profile_loader.cpp](../src/daemon/profile_loader.cpp), загрузка [win11_profiles.json](../profiles/win11_profiles.json), `SetSelectorProfile`, `RoleHealth`, режим наблюдения на неизвестных сборках, детект `ExplorerPatcher` и `StartAllBack` (D16), атрибуция сбоев через журнал `Application`/1000 (`RoundlyTAP*`).
  - Сборка `build_all.ps1 -RunTests`: `0` предупреждений в WinUI 3, `ALL RENDER TESTS PASSED` (`avgGpuMs=0.6315 ms`), `267/267` TAP-тестов, `300/300` daemon-тестов.
  - ABI-контракт `Roundly.Settings.exe --verify-structs`: `14/14` структур совпадают по байтам.
  - Автопроверки: `roundlyd.exe --self-check` (exit `0`), `roundly_render.exe --self-test` (`gpu=0.214 ms`, exit `0`).
  - Упаковка: `Roundly_x64.msix` (`66463033` байт, `0` `.pdb` в layout) + `Roundly_x64.appxsym` (`18795123` байт, `5` PDB).
- Этап **M3 («Мультимонитор и горячие обои»)** выполнен и проверен: D2/D3 (изоляция корней XAML и `HWND` по панелям задач), D10/D11 (strip-crop `<= 4 MB` VRAM на полосу и горячая перезагрузка обоев через `WallpaperChanged = 16`).
- Этап **M4 («Плавность и производительность»)** выполнен и проверен: [composition_tree.cpp](../src/tap/composition_tree.cpp) (постоянное Composition-дерево, D4), `ImplicitAnimationCollection`, hover-блик на `GetPointerPositionPropertySet`, 3-кадровый GPU мини-бенч и авто-тир (`perf_gate.ps1`).
- Этап **M5 («Продуктовый слой»)** выполнен и проверен:
  - Мультиязычность `en-US` и `ru-RU`: `STRINGTABLE` в [roundlyd.rc](../src/daemon/roundlyd.rc) и MRT Core [Resources.resw](../src/settings/Strings/en-US/Resources.resw) / [ru-RU](../src/settings/Strings/ru-RU/Resources.resw) + [StringsService.cs](../src/settings/Services/StringsService.cs) (`0` захардкоженной кириллицы в `src/settings/` и `src/daemon/*.{h,cpp}`).
  - Скрытие экспериментального `T3_LiveExact` в UI (в M6 консолидировано в [AppearancePage.xaml](../src/settings/Pages/AppearancePage.xaml) и [BehaviorPage.xaml](../src/settings/Pages/BehaviorPage.xaml)) с сохранением `15/15` C++/C# ABI.
  - Онбординг конфликтов в [MainWindow.xaml](../src/settings/MainWindow.xaml) / [AppPage.xaml](../src/settings/Pages/AppPage.xaml) и opt-in экспорт диагностики ZIP ([DiagnosticsExportService.cs](../src/settings/Services/DiagnosticsExportService.cs): дампы `*.dmp` отключены по умолчанию, пути пользователя редактируются).
  - Сборка `build_all.ps1 -RunTests`: `0` предупреждений в WinUI 3, `roundly_render_tests` `7/7` (`avgGpuMs=0.9111 ms`), `roundly_tap_tests` `663/663`, `roundly_daemon_tests` `374/374`, `Roundly.Settings.Tests` `2362/2362`.
  - Гейт производительности `perf_gate.ps1 -SkipBuild -IdleSeconds 5`: `8/8 PASS` (`avg=0.5911 ms`, `p95=1.1434 ms`, `bench3=1.395 ms`, `stripVram=1.05 MB`, `ABI=15/15`, `idleCpu=0.0000%`, `ws=71.65 MB`).
  - Упаковка: `Roundly_x64.msix` (`66623435` байт, `0` `.pdb` в layout, единый `resources.pri` с `en-US` + `ru-RU`, `984` кандидата по `makepri dump`) + `Roundly_x64.appxsym` (`20247542` байт, `5` PDB).
- Базовая версия задаётся в едином файле [VERSION](../VERSION) (`1.1.0.0`; ранее `1.0.0.0` на M0–M6).
- Подтверждённые факты окружения:
  - В NuGet `Microsoft.WindowsAppSDK.Runtime 2.7.2` имя framework-пакета: `Microsoft.WindowsAppRuntime.2`, издатель `CN=Microsoft Corporation, O=Microsoft Corporation, L=Redmond, S=Washington, C=US`, целевая версия NuGet `2.7.2.0` (локально установлен `2.7.0.0`).
  - Локально установлен MSVC BuildTools `Hostx64\x64` (`14.44.35207`); кросс-скрипт `vcvarsamd64_arm64.bat` на рабочей машине не установлен (для сборки ARM64 требуется доустановка компонента ARM64 BuildTools или CI на `windows-2025` / `windows-11-arm`).
  - Живое внедрение в `explorer.exe` и живой стресс-прогон согласованы пользователем на следующий этап после M5 (со снятием прежнего запрета на остановку `TranslucentTB` ради замены на Roundly), при сохранении строгой изоляции для автотестов.
- Актуальная модель распространения и лицензирования (`v1.1.0.0+`):
  - Свободная лицензия: **GNU GPL v3.0** ([LICENSE](../LICENSE)).
  - Каналы дистрибуции: **GitHub Releases** (публичный репозиторий, portable `.zip`, `.msix`, `.appxsym`, `SHA256SUMS.txt`) и **winget** (`azixxxxx.Roundly`).

---

## 1. Объём релиза: v1.0 / v1.1 (GPL-3.0, GitHub Releases + winget)

| Область | Актуальная архитектура (x64) | Следующие итерации |
|---|---|---|
| Упаковка и дистрибуция | Portable x64 раскладка (`0` PDB в рантайме), единая версия `VERSION` (`1.1.0.0`), публичный GitHub Actions CI и `.msix`/`.appxsym` | ARM64 и дополнительные каналы |
| Жизненный цикл TAP | Отслеживание смерти демона в TAP с авто-откатом меньше 1 с; версионно-независимые `Hello`/`Detach`/`Ping` | Безопасная самовыгрузка DLL (`FreeLibraryAndExitThread`) |
| Совместимость Win11 | Загрузка `win11_profiles.json` в демоне и передача таблицы в TAP; режим наблюдения и `RoleHealth` на неизвестных билдах; детект `ExplorerPatcher` и `StartAllBack` | Онлайн-обновление профилей |
| Мультимонитор | Разделение дерева XAML по панелям задач (`TaskbarInstance`); стекло и регион на всех `Shell_SecondaryTrayWnd`; N конвейеров в одном `roundly_render.exe` | Независимые пресеты на каждый монитор |
| Обои и темы | Горячая перезагрузка: ручная смена, слайдшоу, Spotlight, разные обои на мониторах, кроссфейд, хранение полосы под панелью (~2.3 MB) | - |
| Плавность и GPU | Постоянное дерево `Composition` без пересоздания; `ImplicitAnimationCollection`; hover-блик через `ExpressionAnimation`; авто-тир для слабых iGPU; обработка `DEVICE_REMOVED`/`RESET` | Линза-рефракция под курсором в D3D |
| T3 (WGC live capture) | Скрыть из пользовательского UI в v1.0 (требует `graphicsCaptureWithoutBorder` и отдельной политики конфиденциальности) | Вернуть с `graphicsCaptureWithoutBorder` и явным согласием |
| Диагностика | Единый ротируемый `roundly_log`, `MiniDumpWriteDump` для демона и рендера, `LogBatch` от TAP, экспорт ZIP без персональных данных, подсчёт сбоев только по модулю `RoundlyTAP*` | Opt-in телеметрия |
| Продукт и локализация | Свободное ПО (GNU GPL v3.0); локализация `en-US`/`ru-RU` (Settings + трей); онбординг конфликтов; Material-First `Schema v4` | Импорт/экспорт пресетов, доп. темы |
| Выпуск и CI | Публичная сборка в GitHub Actions CI, GitHub Releases по тегам, winget-манифест, прогон WACK на x64 при публикации MSIX, регламент Patch Tuesday | Автоматизация публикации релизов |

---

## 2. Реестр дефектов, выявленных аудитом (D1-D19)

| # | Где | Суть дефекта | Риск / влияние | Этап / статус |
|---|---|---|---|---|
| D1 | [main.cpp](../src/daemon/main.cpp), [watchdog.cpp](../src/daemon/watchdog.cpp) | Staging в виртуализированный `%LOCALAPPDATA%\Roundly\stage`; версия захардкожена `L"1.0.0"` | В MSIX путь виртуализируется в `LocalCache`, `explorer.exe` не находит DLL и `InitializeXamlDiagnosticsEx` падает | M1 (исправлено) |
| D2 | [tap_site.cpp](../src/tap/tap_site.cpp) | Элементы всех панелей лежат в общих коллекциях без группировки по `HWND` | При 2+ мониторах кнопки и рамки смешиваются | M3 (исправлено) |
| D3 | [tap_site.cpp](../src/tap/tap_site.cpp) | Нативный фон гасится на всех панелях, но регион и стекло ставятся только на primary | Вторичные панели становятся пустыми и прозрачными | M3 (исправлено) |
| D4 | [tap_site.cpp](../src/tap/tap_site.cpp), [composition_tree.cpp](../src/tap/composition_tree.cpp) | При каждом refresh заново создаются `ContainerVisual`/`SpriteVisual`/`HostBackdropBrush` | Мерцание, невозможность плавных анимаций, лишние аллокации в `explorer.exe` | M4 (исправлено) |
| D5 | [tap_site.cpp](../src/tap/tap_site.cpp) | TAP не отслеживает завершение процесса демона | При падении демона или удалении пакета панель остаётся в стиле без управления | M1 (исправлено) |
| D6 | [tap_site.cpp](../src/tap/tap_site.cpp), [roundly_ipc.h](../src/shared/roundly_ipc.h) | Строгая проверка `hdr.version == kProtocolVersion` для всех сообщений | При обновлении новый демон не может отправить `Detach` старому TAP; конфликт на `kTapPipeName` | M1 (исправлено) |
| D7 | [tap_site.cpp](../src/tap/tap_site.cpp) | `TransferSurfaceHandle` допускает `reserved == 0` и делает `CloseHandle` без валидации | Другой процесс того же пользователя может закрыть чужой handle в `explorer.exe` | M1 (исправлено) |
| D8 | [render_worker_main.cpp](../src/render/render_worker_main.cpp), [AppxManifest.xml](../packaging/AppxManifest.xml) | T3 WGC запрашивает borderless capture без capability в манифесте | Жёлтая рамка/отказ захвата и дополнительные требования privacy policy | M5 (скрыт в UI для v1.0; WGC в v1.1) |
| D9 | [glass_renderer.cpp](../src/render/glass_renderer.cpp) | Не обрабатываются `DXGI_ERROR_DEVICE_REMOVED` / `DEVICE_RESET` | После TDR драйвера рендер остаётся жив и рисует пустоту | M1 (исправлено) |
| D10 | [render_worker_main.cpp](../src/render/render_worker_main.cpp), [state_engine.cpp](../src/daemon/state_engine.cpp) | Обои перечитываются только при смене монитора или края | Смена обоев, тема и слайдшоу не обновляют фон стекла | M3 (исправлено) |
| D11 | [wallpaper_baker.cpp](../src/render/wallpaper_baker.cpp) | Хранится полная текстура обоев до `4096x4096` BGRA | Лишний расход VRAM (до ~64 MB на монитор) на слабых iGPU | M3 (исправлено) |
| D12 | [AppxManifest.xml](../packaging/AppxManifest.xml) | `MinVersion="10.0.22621.0"` при профилях от `26100` | Установка на неподдерживаемых Win11 22H2/23H2 | M1 (исправлено) |
| D13 | [AppxManifest.xml](../packaging/AppxManifest.xml), [Strings](../src/settings/Strings) | Первым стоит `ru-RU`, текст описания захардкожен по-русски | Русский по умолчанию на глобальном рынке | M1 + M5 (исправлено) |
| D14 | [AppxManifest.xml](../packaging/AppxManifest.xml) | Плейсхолдеры `Name="Roundly.TaskbarGlass"`, `Publisher="CN=Roundly"` | Отклонение пакета при загрузке в бесплатный Store без боевых Identity/Publisher | M6 |
| D15 | [Roundly.Settings.csproj](../src/settings/Roundly.Settings.csproj), [AppxManifest.xml](../packaging/AppxManifest.xml) | Зависимость `Microsoft.WindowsAppRuntime.2`: NuGet 2.7.2 требует `2.7.2.0` (локально `2.7.0.0`) | Перед релизным MSIX выставить `2.7.2.0` после проверки на целевой ВМ | M1 + M6 |
| D16 | [watchdog.cpp](../src/daemon/watchdog.cpp) | Проверяются только `ExplorerTAP.dll`, `windhawk`, `taskbar-styler` | Не детектируются `ExplorerPatcher` и `StartAllBack` | M2 (исправлено) |
| D17 | `StoreLicenseService.cs` (удалён) | Исторический черновик гейтинга v0; удалён в M2; с возвратом к GPL-3.0 лицензирование обеспечивает [LICENSE](../LICENSE) | Закрыт |
| D18 | [main.cpp](../src/daemon/main.cpp), [src/settings](../src/settings) | UI и меню трея полностью на русском без MRT `.resw` и `.rc` | Отсутствует поддержка `en-US` | M5 (исправлено) |
| D19 | [render_worker_main.cpp](../src/render/render_worker_main.cpp) | Во время обслуживания pipe-клиента WGC-события не обрабатываются | Актуально только при включении T3 в v1.1 | v1.1 |

---

## 3. Архитектурные решения по пробелам

1. **Профили [win11_profiles.json](../profiles/win11_profiles.json) (M2, реализовано).** JSON парсится только в `roundlyd.exe` чистым C++17 парсером, выбор профиля идёт по `build + UBR`. В TAP уходит готовый POD `RoundlySelectorProfile` (`SetSelectorProfile`, `11644` B). На сборках выше максимальной известной TAP запускается в режиме наблюдения: классифицирует дерево и шлёт `RoleHealth`; стиль включается только при наличии всех критичных узлов.
2. **Мультимонитор, постоянное дерево и hover-блик (M3-M4, реализовано).** В TAP элементы разделяются по корню XAML и `HWND` корневой панели задач (`group_roles_by_root` + `IDesktopWindowXamlSourceNative::get_WindowHandle` -> `GetAncestor(GA_ROOT)`, M3). Постоянная иерархия [PersistentGlassVisualTree](../src/tap/composition_tree.h) (`Container(clip)` -> `ExternalSurface` / `Backdrop` / `Tint` / `Highlight`, M4) обновляет размеры и геометрию без пересоздания (`creation_count == 1`), через `ImplicitAnimationCollection` (200 ms, отключается при reduce motion и battery saver). Hover-блик строится в compositor через `GetPointerPositionPropertySet` + `ExpressionAnimation` только между `PointerEntered`/`PointerExited` (с fallback на `PointerMoved` только при отсутствии `GetPointerPositionPropertySet`).
3. **Один `roundly_render.exe` на N мониторов (M3-M4, реализовано).** Одно D3D11-устройство и N `MonitorPipeline`, индексируемых по `szDevice` + `MONITORINFOEXW::rcMonitor` (сопоставление с `IDesktopWallpaper::GetMonitorRECT`, не по числовому индексу). В VRAM хранится только полоса под панелью плюс запас на блюр (`1.05-1.41 MB` вместо ~64 MB). На старте выполняется 3-кадровый мини-бенч (`RunStartupMiniBenchmark`, 8 прогревных кадров + медиана по `FlushGpuQueries`); при WARP, `>2.0 ms`, живых обоях или экономии батареи включается `T1_CompositionLive` (`EvaluateAutoTierPolicy`).
4. **Горячая перезагрузка обоев и слайдшоу (M3).** Событийное ожидание в `WaitForMultipleObjects`: сообщение `WallpaperChanged` от демона (`WM_SETTINGCHANGE`), `RegNotifyChangeKeyValue` по веткам `Desktop`/`Wallpapers` и `ReadDirectoryChangesW` по `%APPDATA%\Microsoft\Windows\Themes` с debounce 300 ms и проверкой подписи файла `path+size+mtime`. Смена подложки идёт атомарно через кроссфейд 300 ms, далее 0 FPS в простое.
5. **Логи, дампы падений и диагностика (M1, M2, M5).** Статическая библиотека [roundly_log.h](../src/shared/roundly_log.h) / [roundly_log.cpp](../src/shared/roundly_log.cpp) (ротация 5 x 1 MB, кольцевой буфер с фоновым потоком). В `RoundlyTAP.dll` файлового ввода-вывода и глобальных фильтров исключений нет: логи уходят в демон через `LogBatch`. Демон и рендер ставят `SetUnhandledExceptionFilter` + `MiniDumpWriteDump`, хранят до 5 дампов. Safe mode увеличивается только при подтверждении сбоя `RoundlyTAP*` в журнале Application/1000. Экспорт диагностики в Settings собирает ZIP (дампы включаются только по отдельному чекбоксу пользователя).
6. **Локализация и атрибуция (M5 / обновлено в `1.1.0.0`).** MRT Core `.resw` (`en-US` и `ru-RU`, `x:Uid`, `ResourceLoader`) и `STRINGTABLE` в ресурсах демона. Лицензионные строки соответствуют свободной лицензии GNU GPL v3.0.

---

## 4. Последовательный план работ (исторический журнал M0-M6 и релиз `1.1.0.0`)

### M0. Историческая базовая фиксация (superseded в `1.1.0.0`)
- **Исторический контекст:** первоначальный коммит публиковался как open-source черновик (`v1.0.0.0`). В `v1.1.0.0` проект остаётся свободным ПО под **GNU GPL v3.0** и распространяется через GitHub Releases и winget.

### M1. Ядро и MSIX-блокеры (выполнен и проверен)
- **Сделано:** `Hello`/`Detach`/`LogBatch`, `roundly_log` + `MiniDumpWriteDump`, прямой путь TAP в MSIX, `|pid=<daemon>`, авто-откат TAP при падении демона, строгая проверка `TransferSurfaceHandle` (D7), `DEVICE_REMOVED`/`RESET` (`exit 3`), флаги безопасности `/guard:cf`/`/CETCOMPAT`/`/HIGHENTROPYVA`, `MinVersion="10.0.26100.0"`, `en-US` первым языком, `.appxsym`.

### M2. Совместимость и профили (выполнен и проверен)
- **Сделано:** `profile_loader.{h,cpp}`, загрузка всех 4 профилей из [win11_profiles.json](../profiles/win11_profiles.json), граничные тесты сборок, режим наблюдения + `RoleHealth` на неизвестных сборках, детект `ExplorerPatcher` и `StartAllBack` (D16), атрибуция сбоев Event Log `Application`/1000 (`RoundlyTAP*`), расширение ABI-контракта до `14/14` структур.

### M3. Мультимонитор и горячие обои (выполнен и проверен)
- **Сделано:** изоляция корней XAML и панелей задач по `HWND` в [selector_engine.cpp](../src/tap/selector_engine.cpp) / [tap_site.cpp](../src/tap/tap_site.cpp) (`IDesktopWindowXamlSourceNative`, `compute_monitor_rect_key`, D2/D3); CPU strip-crop в [wallpaper_baker.cpp](../src/render/wallpaper_baker.cpp) для всех 4 краёв и 6 режимов масштабирования (`<= 4 MB` VRAM на полосу, `1.05 MB` на `2880x48`, `1.41 MB` на `3840x96`, D11); общий `ID3D11Device` на N `MonitorPipeline` и кроссфейд `t2` 300 ms в [glass_renderer.cpp](../src/render/glass_renderer.cpp) / [roundly_glass.hlsl](../src/render/shaders/roundly_glass.hlsl); событийный `WallpaperChangeWatcher` (`RegNotifyChangeKeyValue` + `ReadDirectoryChangesW` + `WM_SETTINGCHANGE` через `WallpaperChanged = 16`) с debounce 300 ms в [render_worker_main.cpp](../src/render/render_worker_main.cpp) и [state_engine.cpp](../src/daemon/state_engine.cpp) / [main.cpp](../src/daemon/main.cpp) (D10); расширение ABI-контракта до `15/15` структур (`RoundlySurfaceRequestPayload` `16` B).
- **Проверено:** `roundly_render_tests.exe` (`6/6`, `Benchmark24Sdf2880x96` `avgGpuMs=0.5845 ms < 2.0 ms`), `roundly_tap_tests.exe` (`291/291`), `roundly_daemon_tests.exe` (`309/309`), `Roundly.Settings.exe --verify-structs` (`15/15`), `roundlyd.exe --self-check` (`exit 0`), `roundly_render.exe --self-test` (`stripVram=1.05 MB, gpu=0.257 ms`), `packaging/build_msix.ps1` (`Roundly_x64.msix` + `.appxsym`, `0` `.pdb` в `layout`).

### M4. Плавность и производительность (выполнен и проверен на автономных гейтах)
- **Сделано:** постоянное Composition-дерево [composition_tree.h](../src/tap/composition_tree.h) / [composition_tree.cpp](../src/tap/composition_tree.cpp) без пересоздания визуалов (`creation_count == 1`, D4), дедупликация клипа, `ImplicitAnimationCollection` (200 ms с отключением при Reduce Motion / Battery Saver), hover-блик через `GetPointerPositionPropertySet` + `ExpressionAnimation` в [tap_site.cpp](../src/tap/tap_site.cpp); 3-кадровый GPU мини-бенч (`RunStartupMiniBenchmark`), детектор WARP (`IsSoftwareAdapter`) и политика авто-тира (`EvaluateAutoTierPolicy`) в [glass_renderer.cpp](../src/render/glass_renderer.cpp), [render_worker_main.cpp](../src/render/render_worker_main.cpp) и [main.cpp](../src/daemon/main.cpp); скрипт автоматической проверки [perf_gate.ps1](../scripts/perf_gate.ps1).
- **Проверено:** `scripts/build_all.ps1 -RunTests` (`0` предупреждений, `roundly_render_tests` `7/7`, `roundly_tap_tests` `663/663`, `roundly_daemon_tests` `309/309`); `scripts/perf_gate.ps1 -SkipBuild -IdleSeconds 5` (`7/7 PASS`: `avg=0.7759ms < 2.0ms`, `p95=1.5399ms < 2.5ms`, `bench3=1.484ms < 2.0ms`, `stripVram=1.05MB <= 4.0MB`, `ABI=15/15`, `roundlyd --self-check exit 0`, изолированный idle CPU `singleCore=0.0000% < 0.1%`, RAM `71.80MB < 120MB`); `packaging/build_msix.ps1` (`Roundly_x64.msix` + `.appxsym`, `0` PDB в `layout`). Живой стресс-прогон `PresentMon` / `WPR` на реальном `explorer.exe` / ВМ вынесен в финальную проверку версии 1.0 (безопасно по локальному правилу изоляции от живого `TranslucentTB`).

### M5. Продуктовый слой (выполнен и проверен)
- **Сделано:** двуязычная локализация `en-US` + `ru-RU` в [roundlyd.rc](../src/daemon/roundlyd.rc) (`STRINGTABLE` через `FindResourceExW`) и MRT Core [Resources.resw](../src/settings/Strings/en-US/Resources.resw) / [ru-RU](../src/settings/Strings/ru-RU/Resources.resw) + [StringsService.cs](../src/settings/Services/StringsService.cs) (`368/368` ключей, `0` кириллицы в XAML/CS и `daemon/*.{h,cpp}`); сокрытие `T3_LiveExact` в UI (D8) при сохранении ABI `15/15`; онбординг конфликтов в `MainWindow`/`SystemPage`; opt-in экспорт диагностики ZIP в [DiagnosticsExportService.cs](../src/settings/Services/DiagnosticsExportService.cs) без персональных путей; `tests/settings_tests/SettingsProductTests.cs`; единый многоязычный `resources.pri` и проверка `makepri dump` в [build_msix.ps1](../packaging/build_msix.ps1).
- **Проверено:** `scripts/build_all.ps1 -RunTests` (`0` предупреждений, `roundly_render_tests` `7/7`, `roundly_tap_tests` `663/663`, `roundly_daemon_tests` `374/374`, `Roundly.Settings.Tests` `2362/2362`), `scripts/perf_gate.ps1 -SkipBuild -IdleSeconds 5` (`8/8 PASS`), `packaging/build_msix.ps1` (`Roundly_x64.msix` `66623435` B + `Roundly_x64.appxsym` `20247542` B, `0` `.pdb` в layout, `resources.pri` содержит `en-US` и `ru-RU`).

### M6. Публикация x64 и автоматизация релиза (репозиторная часть выполнена; внешние шаги до тега v1.0)
- **Сделано в репозитории:**
  - Автоматизирован живой стресс-прогон [live_soak.ps1](../scripts/live_soak.ps1) (`-ForceDetach` по флагу) и исправлены проблемы на живом `explorer.exe`: замена глобального `EVENT_OBJECT_DESTROY..HIDE` WinEvent-хука на `RegisterShellHookWindow` в [state_engine.cpp](../src/daemon/state_engine.cpp) (снижение простоя демона `0.7283% -> 0.0000%` CPU), изоляция `|tappipe=` в [tap_site.cpp](../src/tap/tap_site.cpp) / [tap_tests.cpp](../tests/tap_tests/tap_tests.cpp), ограничение `outerMarginEnds` фактическими элементами (`Clock`/`Start` без обрезки на 200% DPI) в [rgn_calculator.cpp](../src/tap/rgn_calculator.cpp), синхронизация UI-отката в `Detach` (`tap_site.cpp`) и старт [render_worker_main.cpp](../src/render/render_worker_main.cpp) с живыми координатами `AppBar` (исключён стартовый скачок `2880x48` / `20.7 MB` VRAM).
  - Полировка WinUI 3 и сборки x64: фикс краша `0x802B000A` (`Slider Minimum > 0` при `InitializeComponent()`) в `MaterialPage`/`LayoutPage`/`DynamicRulesPage`, HiDPI масштабирование `MoveAndResize` + `--page=<tag>` / `--no-autolaunch-daemon` в [MainWindow.xaml.cs](../src/settings/MainWindow.xaml.cs) / [Program.cs](../src/settings/Program.cs), автозапуск соседнего `roundlyd.exe` из настроек ([AppStateService.cs](../src/settings/Services/AppStateService.cs)), реанимация `ApplyPreset -> kMsgRequestAttach` после `ResetTaskbar` ([main.cpp](../src/daemon/main.cpp)) и явное копирование `.xbf`/`.pri` при `dotnet publish` в [build_portable_zip.ps1](../packaging/build_portable_zip.ps1) и [build_msix.ps1](../packaging/build_msix.ps1).
  - Поддержка `--allow-warp` в [render_tests.cpp](../tests/render_tests/render_tests.cpp), multi-arch сборка `-Arch x64|arm64` / `-AllowWarp` в [build_all.ps1](../scripts/build_all.ps1), полный E2E-гейт [verify_x64_release.ps1](../scripts/verify_x64_release.ps1), обёртка WACK [run_wack_x64.ps1](../scripts/run_wack_x64.ps1) и `SHA256SUMS.txt`.
  - Фокус x64-пайплайна: workflow [`.github/workflows/ci.yml`](../.github/workflows/ci.yml) (`windows-2025`, `x64`), регламент [RUNBOOK_PATCH_TUESDAY.md](RUNBOOK_PATCH_TUESDAY.md) и заметки по дистрибуции [STORE_NOTES.md](../packaging/STORE_NOTES.md) (манифесты `winget` переехали в `microsoft/winget-pkgs`, версия `1.1.0.0`). Выпуск `ARM64` перенесён на следующий этап.
  - Оптическая и UI-полировка для Win11 `26300.10075` (`200% DPI`): симметричная подгонка островков по `content`-боксам и концентрическое сужение штатного `BackgroundElement`/`BackgroundBorder` + сдвиг `RunningIndicator` через `PropertyRollbackJournal`; фильтрация off-screen кнопок и разделение `"РУС"` (`NonActivatableStack`) / иконок `ControlCenter`; прямоугольный `HRGN` с объединением близких соседей (`rgnRects=3` без подрезки углов и тени); оптическое стекло T1 (`CompositionEffectBrush` + направленный блик + инверсная тень + 3-слойный AA-ободок) и T2 (`sdSquircleL2`, предварительно размытая текстура `t3`, 3-слойная кромка, byte-array HLSL); высококонтрастные словари темы WinUI 3 (`Dark`/`Light`/`Default`) и 1:1 DPI-масштаб предпросмотра `SwapChainPanel` (`RoundlyPreview_SetScale`).
  - Единая подгонка активной рамки `compute_chrome_fit()` (`ADR-011`) и потребительский WinUI 3 UI: общая математика [roundly_chrome_fit.h](../src/shared/roundly_chrome_fit.h), объединённый нижний островок `System` в `Islands` (`rgnRects=3`) и капсула `System` в `IndividualElements` (`rgnRects=2`, круги `38x38` DIP), откат `Border.BorderThickness=0` и защита `LaunchListButton` (`ah=55 DIP`) в [tap_site.cpp](../src/tap/tap_site.cpp), per-island объём тела `m_bodyVisual` в T1 ([composition_tree.cpp](../src/tap/composition_tree.cpp)) + `outLocalUv` в T2 ([roundly_glass.hlsl](../src/render/shaders/roundly_glass.hlsl)), живой аудит `[FITCHECK]`, а также переработка настроек в 3 страницы ([AppearancePage.xaml](../src/settings/Pages/AppearancePage.xaml), [BehaviorPage.xaml](../src/settings/Pages/BehaviorPage.xaml), [AppPage.xaml](../src/settings/Pages/AppPage.xaml)) с неразрушающим переключением стилей `ApplyStylePreservingBehaviorAsync` и обратной совместимостью CLI-маршрутов.
- **Проверено локально (`x64`, Windows 11 `26300.10075`):**
  - `scripts/build_all.ps1 -Arch x64 -RunTests`: `0` предупреждений, `roundly_render_tests` `7/7` (`avgGpuMs=0.4914 ms`, `p95=0.6221 ms`, `bench3=0.230 ms`), `roundly_tap_tests` `2840/2840` (включая `G1-G10`, `R1-R5`, `S1`, `C1`, `F1-F12` и `m_bodyVisual`), `roundly_daemon_tests` `374/374`, `Roundly.Settings.Tests` `3348/3348` (`475/475` ключей `.resw`, `0` `{Binding}`, `1:1` `x:Uid`).
  - `scripts/live_soak.ps1 -IdleSeconds 15 -ForceDetach`: PASSED (`explorer.exe` `PID 41252` без сбоев, `roundlyd.exe` `0.0000%` idle CPU / `14.87 MB` WS, `roundly_render.exe` `0.0000%` idle CPU / `71.92 MB` WS, `rgnRects=3/1/2`, установившийся `[FITCHECK]` `viol=0 vsm=0`, hover `(48,166)`, 8 пресетов + `Islands` + `ChromebookPill` + `IndividualElements` + 16-switch burst + маршруты `Roundly.Settings.exe` (`appearance`/`behavior`/`app`/`rules`/`system`) с кодом выхода `0`, `ResetTaskbar` `rgnType=0`, `0` сирот и `0` падений Event ID `1000`).
  - `scripts/verify_x64_release.ps1`: `perf_gate.ps1` `8/8 PASS` (`avg=0.5229 ms`, `p95=1.3723 ms`, `bench3=0.428 ms`, `stripVram=1.05 MB`, `ABI=15/15`, `isolatedCpu=0.0000%`, `ws=75.78 MB`), `Roundly_x64.msix` (`66766586` B, `0` `.pdb`, `resources.pri` `en-US`+`ru-RU` и `.xbf`), `.appxsym` (`21043455` B, `5` PDB), portable `.zip` (`65481249` B, `250` entries, `0` `.pdb`, автономная проверка распакованного ZIP без глобального `.NET` SDK и автозапуск `roundlyd`), `SHA256SUMS.txt`; `scripts/run_wack_x64.ps1` без прав администратора корректно выходит с кодом `2`.
- **Внешние релизные шаги (GitHub Releases / winget / Store / Подпись кода):**
  - **GitHub Releases + winget:** тег `v1.1.0.0` запускает CI-сборку и публикацию ассетов; манифест `azixxxxx.Roundly` отправляется в `microsoft/winget-pkgs`. Бинарники не подписаны коммерческим сертификатом (возможно предупреждение SmartScreen).
  - **При публикации в Microsoft Store (D14 / D15):** подставить боевые Partner Center `Identity`/`Publisher` в [AppxManifest.xml](../packaging/AppxManifest.xml), проверить `-WinAppRuntimeMinVersion 2.7.2.0` на чистой ВМ Win11 и выполнить `powershell -ExecutionPolicy Bypass -File .\scripts\run_wack_x64.ps1 -SelfSign` из консоли администратора (`OVERALL_RESULT="PASSED"`).

---

## 5. Ключевые риски и меры снижения

| Риск | Оценка | Меры |
|---|---|---|
| Сертификация Store (инъекция в `explorer.exe`) | Средняя / критичная | Прецедент `TranslucentTB`, прозрачные Notes for certification (сброс через трей, отсутствие прав администратора и изменения системных файлов, safe mode) |
| Падение WACK или отказ `runFullTrust` | Средняя / средняя | Флаги `/guard:cf`/`/CETCOMPAT`, проверка framework dependency `2.7.2.0`, ранние прогоны WACK |
| Ломка XAML-дерева после обновлений Windows 11 | Высокая / критичная | Загрузка `win11_profiles.json` + режим наблюдения `RoleHealth` + watchdog + тест Insider Release Preview и регламент Patch Tuesday |
| Обновление пакета при загруженном TAP | Высокая / высокая | Версионно-независимый `Detach` + слежение за PID демона с авто-откатом |
| SmartScreen и подпись сборок | Средняя / средняя | Неподписанные бинарники сопровождаются предупреждением SmartScreen; для Store MSIX подпись добавляет Microsoft при публикации |
| Отсутствие ARM64-железа для теста | Средняя / высокая | CI-сборка ARM64 и тест на ARM64-устройстве/ВМ до заявления поддержки ARM64 |

---

## 6. Открытые вопросы

1. Целевой архитектурой зафиксирован `x64`; публикация `ARM64` перенесена на последующие версии. Дистрибуция идёт через GitHub Releases и winget; при параллельной публикации в Store дополнительно требуются WACK с правами администратора и Partner Center `Identity`/`Publisher`.
