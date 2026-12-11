# Privacy Policy / Политика конфиденциальности

Last updated: 2026-12-11

## English

**Roundly** is free and open-source software licensed under the **GNU General Public License v3.0 (GPL-3.0)**.

- **No telemetry or analytics:** Roundly does not collect, track, log remotely, sell, or transmit usage analytics, crash telemetry, advertising identifiers, or personal data.
- **No network connections:** The background service (`roundlyd.exe`), taskbar extension (`RoundlyTAP.dll`), Direct3D 11 renderer (`roundly_render.exe`), and settings app (`Roundly.Settings.exe`) operate 100% locally offline and do not open outbound network connections.
- **Local storage only:** User preferences, rotating diagnostic logs, and optional local crash minidumps are stored strictly on your device under `%LOCALAPPDATA%\Roundly\` (or the package LocalState directory when installed via MSIX).
- **Opt-in diagnostics export:** Exporting a support ZIP archive from the **App** page is always manually triggered by the user. Crash dumps (`*.dmp`) are **excluded by default**, and local user profile paths are redacted before creating the archive.
- **Non-destructive system behavior:** Roundly attaches strictly to your current user's desktop taskbar via the standard Windows XAML Diagnostics API without administrator privileges and automatically restores native taskbar visuals on pause, reset, or exit.
- **Contact:** [github.com/azixxxxx/roundly/issues](https://github.com/azixxxxx/roundly/issues)

## Русский

**Roundly** является свободным программным обеспечением с открытым исходным кодом под лицензией **GNU General Public License v3.0 (GPL-3.0)**.

- **Отсутствие телеметрии и аналитики:** Roundly не собирает, не отслеживает, не продаёт и не передаёт аналитику использования, отладочную телеметрию, рекламные идентификаторы или персональные данные.
- **Отсутствие сетевых подключений:** фоновая служба (`roundlyd.exe`), расширение панели задач (`RoundlyTAP.dll`), движок рендеринга (`roundly_render.exe`) и приложение настроек (`Roundly.Settings.exe`) работают полностью локально на вашем устройстве без исходящих сетевых запросов.
- **Только локальное хранение:** настройки, ротируемые журналы и локальные дампы сбоев сохраняются исключительно на вашем устройстве в `%LOCALAPPDATA%\Roundly\` (или в изолированном каталоге LocalState при установке из MSIX).
- **Добровольный экспорт диагностики:** создание диагностического ZIP-архива на странице «Приложение» запускается только вручную. Файлы дампов (`*.dmp`) отключены по умолчанию, а пути с именем локальной учётной записи автоматически заменяются при сборке архива.
- **Недеструктивная работа:** Roundly работает без прав администратора в рамках сессии текущего пользователя через стандартный Windows XAML Diagnostics API и автоматически возвращает исходный вид панели задач при паузе, сбросе или выходе.
- **Обратная связь:** [github.com/azixxxxx/roundly/issues](https://github.com/azixxxxx/roundly/issues)
