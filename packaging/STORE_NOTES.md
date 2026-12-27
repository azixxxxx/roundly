# Заметки по дистрибуции (GitHub Releases / winget / Microsoft Store), WACK и подписи кода (`v1.3.0.0`)

Документ содержит чек-лист подготовки бесплатного open-source пакета Roundly `1.3.0.0` (GNU GPL v3.0), готовые карточки описания (`en-US` / `ru-RU`), раскрытие использования `Windows.Graphics.Capture` (`graphicsCaptureWithoutBorder`), команды локальной сертификации Windows App Certification Kit (WACK) и заметки по цифровой подписи.

## 1. Сборка релизного MSIX под Microsoft Partner Center (D14 / D15)

После регистрации бесплатного имени приложения в Partner Center подставьте боевые `IdentityName`, `Publisher` (`CN=<GUID>`) и `PublisherDisplayName` прямо параметрами в `packaging/build_msix.ps1` (без правки шаблона `AppxManifest.xml` вручную):

```powershell
powershell -ExecutionPolicy Bypass -File .\packaging\build_msix.ps1 `
  -Arch x64 `
  -IdentityName "<PARTNER_CENTER_PACKAGE_IDENTITY_NAME>" `
  -Publisher "CN=<PARTNER_CENTER_PUBLISHER_GUID>" `
  -PublisherDisplayName "<PARTNER_CENTER_PUBLISHER_DISPLAY_NAME>" `
  -WinAppRuntimeMinVersion 2.7.2.0
```

- **D14 (Identity / Publisher):** `build_msix.ps1` обновляет `<Identity Name=... Publisher=.../>`, `<PublisherDisplayName>` и ключ `makepri.exe /in <IdentityName>`, а также проверяет наличие `Version="1.3.0.0"`, `rescap:Capability Name="runFullTrust"` и `uap11:Capability Name="graphicsCaptureWithoutBorder"` до и после вызова `makeappx.exe`.
- **D15 (`WindowsAppRuntime.2` `2.7.2.0`):** минимальная версия runtime зафиксирована на `2.7.2.0` синхронно с `Microsoft.WindowsAppSDK` в `Roundly.Settings.csproj`; перед публикацией в Store проверьте установку на чистой ВМ Windows 11 (`26100+`).
- Не забудьте приложить в Partner Center **оба** файла: `packaging\out\Roundly_x64.msix` и `packaging\out\Roundly_x64.appxsym` (`*.pdb` уже вынесены из `layout/`).

## 2. Готовый текст "Notes for certification" (Partner Center)

```text
Roundly 1.3.0.0 is a free and open-source desktop utility (GNU GPL v3.0) that customizes the visual appearance of the native Windows 11 taskbar with 4 clean materials (Liquid Glass, Frosted, Mica, Solid), 4 native shapes (Islands, Floating Bar, Circles, Docked), live wallpaper refraction, and event-driven dynamic states.
Official product page & support: <OFFICIAL_PRODUCT_AND_SUPPORT_URL>
Privacy policy: PRIVACY.md (bundled inside the package and published on the official repository)

Use of runFullTrust & XAML Diagnostics API:
1. Like established Store utilities such as TranslucentTB, Roundly uses the standard Windows desktop API InitializeXamlDiagnosticsEx (from Windows.UI.Xaml.dll) to load its lightweight in-process helper RoundlyTAP.dll (CLSID {8E4C7D21-9A5B-4C3E-B61F-2D8A4E9C7B03}) into the current user's explorer.exe UI thread solely to apply Windows.UI.Composition visual brushes and custom HRGN island clipping matching user preferences.
2. Roundly runs strictly at standard user privilege (asInvoker, no UAC elevation, no kernel drivers, no modification of system binaries on disk, and no shell replacement).
3. All heavy rendering runs out-of-process in roundly_render.exe using Direct3D 11 and DirectComposition, communicating over current-user ACL-restricted Named Pipes.

Use of Windows Graphics Capture (uap11:Capability Name="graphicsCaptureWithoutBorder"):
1. Purpose: Exclusively local, in-GPU-memory taskbar strip sampling when a third-party live wallpaper engine (such as Rastra, Wallpaper Engine, or Lively Wallpaper) is active, so Liquid Glass refraction matches animated desktop backgrounds without Windows displaying a yellow capture border around the wallpaper.
2. Privacy guarantee: Zero disk recording, zero frame saving, zero network transmission, and zero telemetry. Roundly opens no outbound network connections.
3. User control & automatic pause: Can be disabled at any time via the Pause switch in Roundly Settings / system tray or by selecting Balanced (Windows Composition) / Battery Saver under Render engine on the App page; automatically paused during fullscreen applications, games, Battery Saver, and idle states.

Safety & User Recovery:
- Zero-install Safe Preview: Reviewers can also run "roundlyd.exe --try" to evaluate Roundly strictly in memory without writing config.json or autostart registry entries.
- Crash-loop Safe Mode: If explorer.exe crashes unexpectedly during visual attachment (verified via Application Event ID 1000 attribution on RoundlyTAP*), roundlyd.exe automatically activates Safe Mode and ceases XAML diagnostics attachment until the user resolves any conflict.
- Instant Rollback: Closing roundlyd.exe or clicking "Reset appearance" / "Reset taskbar" (available both in the system tray context menu and on the App page of Roundly Settings) immediately restores native taskbar Composition visuals and removes custom window regions (SetWindowRgn NULL).

Testing Notes for Reviewers:
- Launch Roundly -> Settings opens the WinUI 3 configuration UI.
- Toggle materials ("Liquid Glass", "Frosted", "Mica", "Solid") and shapes ("Islands", "Floating Bar", "Circles", "Docked") on the Appearance page to observe non-destructive live taskbar updates.
- Open the system tray icon -> "Reset Appearance" (or close Roundly from the tray menu / App page) to verify immediate restoration of the stock Windows 11 taskbar.
```

## 3. Карточка Partner Center (Store Listing Pack)

- **Category:** `Utilities & tools` -> `System` / `Personalization`
- **Age rating:** `IARC 3+` / `Everyone` (zero telemetry, ads, IAP, UGC, or network calls)
- **License & distribution:** Free and open-source software (GNU GPL v3.0), GitHub Releases + winget + optional Store listing
- **Privacy policy URL:** `<OFFICIAL_PRIVACY_POLICY_URL>`
- **Website & Support URL:** `<OFFICIAL_PRODUCT_URL>` / `<OFFICIAL_SUPPORT_URL>`
- **Store Box Art (`300x300` PNG):** `assets/StoreAppIcon300x300.png` (плюс MSIX тайлы `assets/StoreLogo.png`, `assets/Square44x44Logo*.png`, `assets/SmallTile.png`, `assets/Square150x150Logo.png`, `assets/Wide310x150Logo.png`, `assets/SplashScreen.png`)
- **Suggested Screenshots (16:9 / desktop capture):**
  1. `Roundly.Settings` (страница «Оформление» с живым `SwapChainPanel`-предпросмотром) + панель задач `Islands` (`Liquid Glass`)
  2. Панель задач `Floating Bar` (объединённая плавающая полоса)
  3. Панель задач `Circles` (отдельные круглые элементы)
  4. Страница «Поведение» с авто-правилами состояний

### English (`en-US`)

- **Short description:**
  `Liquid Glass, frosted glass, floating islands, live wallpaper refraction, and dynamic rules for the native Windows 11 taskbar.`
- **Description:**
  `Roundly transforms the native Windows 11 taskbar with real-time Liquid Glass, Frosted, Mica, and Solid materials while keeping stock taskbar behavior untouched.

Choose from four native shapes: modular Floating Islands (Start, Apps, System), Floating Bar capsule, individual Circles, or Docked edge-to-edge bar with squircle geometry clips and Fitts's Law edge click areas. Event-driven rules adapt the taskbar automatically when a window is maximized, Start or Search opens, Battery Saver turns on, or fullscreen apps run with 0% idle background polling.

Live wallpaper engines (Rastra, Wallpaper Engine, Lively) are supported via strictly local in-GPU-memory taskbar strip sampling with zero disk recording, zero network transmission, a user-controllable toggle, and automatic fullscreen pause. Heavy Direct3D 11 and DirectComposition work runs out-of-process, WinUI 3 settings unload when closed, and stopping Roundly instantly restores the stock Windows 11 taskbar. Free and open-source software (GNU GPL v3.0).`
- **Search terms:** `taskbar`, `liquid glass`, `translucent`, `windows 11`, `customization`, `islands`, `blur`
- **Features (bullets):**
  - `4 clean materials: Liquid Glass (0-100% Frost), Frosted, Mica, and Solid rendered via Direct3D 11 & DirectComposition`
  - `4 native shapes: Islands, Floating Bar, Circles, and Docked with true squircle clipping and click-through gaps`
  - `Live wallpaper support (Rastra, Wallpaper Engine, Lively) via strictly local in-GPU-memory WGC strip sampling (zero recording, auto-pauses in fullscreen)`
  - `Zero-polling event-driven rules (Fullscreen, Battery Saver, Start, Search, Maximized, Visible Window)`
  - `Zero-install safe preview mode (roundlyd.exe --try), automatic crash-loop Safe Mode, and instant native taskbar rollback`
  - `Bilingual UI and system tray (English & Russian)`
  - `100% offline, zero telemetry, free and open-source license (GNU GPL v3.0)`

### Русский (`ru-RU`)

- **Краткое описание:**
  `Эффекты Liquid Glass, матовое стекло, плавающие островки, поддержка живых обоев и динамические правила для нативной панели задач Windows 11.`
- **Полное описание:**
  `Roundly преображает нативную панель задач Windows 11: добавляет материалы Liquid Glass, Frosted, Mica и Solid без удаления, перестройки и замены штатной оболочки системы.

Доступны четыре нативные формы: модульные островки (Пуск, приложения, система), плавающая полоса Floating Bar, отдельные круги Circles и классическая полоса Docked со сквиркл-скруглением и сохранением удобства нажатия у края экрана. Событийный движок без таймерного опроса автоматически переключает вид при разворачивании окон, открытии Пуска или Поиска, в режиме экономии заряда и в полноэкранных приложениях.

Движки живых обоев (Rastra, Wallpaper Engine, Lively) поддерживаются через строго локальное сэмплирование полосы под панелью задач в видеопамяти GPU без записи на диск и без сетевой передачи, с переключателем в настройках и автоматической паузой в полноэкранных играх и приложениях. Весь тяжёлый рендеринг вынесен во внешний процесс Direct3D 11 / DirectComposition, интерфейс настроек на WinUI 3 выгружается из памяти при закрытии, а пауза, сброс или выход мгновенно возвращают стандартную панель задач Windows 11. Свободное ПО с открытым исходным кодом (GNU GPL v3.0).`
- **Ключевые слова:** `панель задач`, `taskbar`, `стекло`, `liquid glass`, `windows 11`, `островки`, `оформление`

## 4. Команда прогона WACK (`appcert.exe`)

Windows App Certification Kit требует запуска из консоли с правами администратора. Путь по умолчанию на Windows SDK 10/11:

```powershell
# Автоматизированный запуск из PowerShell от имени администратора
# (сам пересобирает MSIX с -SelfSign, временно ставит сертификат в LocalMachine\TrustedPeople и удаляет только добавленный сертификат в finally;
#  созданный для одного запуска сертификат удаляется из CurrentUser\My, существующий сертификат сохраняется):
powershell -ExecutionPolicy Bypass -File .\scripts\run_wack_x64.ps1 -SelfSign -WinAppRuntimeMinVersion 2.7.2.0

# Или сразу с боевыми Partner Center параметрами + -SelfSign / -SignCertThumbprint:
powershell -ExecutionPolicy Bypass -File .\scripts\run_wack_x64.ps1 `
  -IdentityName "<PARTNER_CENTER_PACKAGE_IDENTITY_NAME>" `
  -Publisher "CN=<PARTNER_CENTER_PUBLISHER_GUID>" `
  -PublisherDisplayName "<PARTNER_CENTER_PUBLISHER_DISPLAY_NAME>" `
  -WinAppRuntimeMinVersion 2.7.2.0 `
  -SelfSign
```

Критерий приёмки: свежий XML-отчёт `wack_x64_<hash16>_<timestamp>_<guid>.xml` имеет корневой `OVERALL_RESULT="PASSED"`, код `appcert.exe` равен `0`, время отчёта не старше начала теста и пакета. Имя отчёта связывает его с SHA-256 проверенного MSIX. Рядом сохраняется `<report>.meta.json` с хешем, временем и кодом завершения. Старый `PASSED` не принимается. Целевая архитектура: `x64`; `ARM64` подключается после отдельной проверки.

## 5. Цифровая подпись сборок (Portable / MSIX)

При публикации в Microsoft Store пакет подписывается самим Microsoft. Публичные сборки в GitHub Releases и portable-бинарники (`roundlyd.exe`, `RoundlyTAP.dll`, `roundly_render.exe`, `roundly_render_core.dll`, `Roundly.Settings.exe`) сейчас не подписаны коммерческим сертификатом (возможно предупреждение SmartScreen).

1. При наличии сертификата подписи кода (Authenticode или Microsoft Trusted Signing) подписывать исполняемые файлы до упаковки финального дистрибутива.
2. Подписывать исполняемые файлы в приватном релизном пайплайне до упаковки финального дистрибутива.

## 6. Релизные ворота CI

- SDK в CI зафиксирован на `10.0.405`; `build_all.ps1` требует эту же версию локально.
- Все `uses` в workflow закреплены на полных SHA коммитов.
- Перед упаковкой артефактов CI проверяет все 6 тестовых наборов (`roundly_contracts_tests`, `roundly_daemon_tests`, `roundly_durability_tests`, `roundly_tap_tests`, `roundly_render_tests`, `Roundly.Settings.Tests`), структуру и права `AppxManifest.xml` (`runFullTrust` и `graphicsCaptureWithoutBorder`), полноту portable ZIP и целостность `SHA256SUMS.txt`.
- Перед выпуском тега выполняются отдельные строгий аппаратный `perf_gate`, WACK и проверка содержимого MSIX/portable ZIP. Совместимость с WARP не заменяет аппаратный допуск.
- Для строгого аппаратного гейта нужен GPU-адаптер. Если стандартный `windows-2025` не предоставляет его, назначьте job `release_checks` на выделенный Windows runner с GPU. Целевые KPI GA: `GPU < 0.28 ms` (жёсткий гейт `avg < 2.0 ms`, `p95 <= 1.2 ms`, `bench3 < 2.0 ms`), `Render WS < 45 MB` (ориентир GA; жёсткий предел `< 120 MB`), `Static Idle == 0.000%` (`< 0.1%`).
- Неподписанный или недоверенный MSIX не публикуется в Store. Локальный `-SelfSign` предназначен только для WACK и не создаёт доверие для пользователей.
