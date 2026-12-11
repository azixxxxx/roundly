# Регламент сопровождения Patch Tuesday и обновлений Windows 11

Этот регламент описывает порядок проверки, диагностики и быстрого обновления селекторных профилей `profiles/win11_profiles.json` при выходе обновлений Windows 11 (Patch Tuesday и каналов Insider Release Preview).

## 1. Предрелизный контроль на Insider Release Preview

Перед вторым вторником каждого месяца (Patch Tuesday) и после каждого накопительного обновления LCU на тестовом стенде выполняется следующий чек-лист:

1. Зафиксировать текущую версию сборки (`HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion`: `CurrentBuildNumber` и `UBR`).
2. Запустить автономные проверки до обновления и после установки LCU:
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\scripts\build_all.ps1 -RunTests
   powershell -ExecutionPolicy Bypass -File .\scripts\perf_gate.ps1 -SkipBuild -IdleSeconds 5
   ```
3. Запустить живую проверку на рабочем столе (если отсутствуют сторонние модификации панели задач):
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\scripts\live_soak.ps1 -IdleSeconds 15
   ```
4. Проверить `%LOCALAPPDATA%\Roundly\logs\roundlyd.log`:
   - строка `Selected profile '...'` должна содержать `observe=0, supported=1` на известных профилях или `observe=1` на новом диапазоне билдов;
   - строка `TAP RoleHealth` должна показывать все критичные роли (`kCriticalRoleMask`: биты `0x1 | 0x2 | 0x4 | 0x8` = `15`, то есть `TaskbarFrame`, `BackgroundControl`, `BackgroundFill`, `ItemsRepeater`).

## 2. Диагностика при срабатывании Observation Mode и RoleHealth

Начиная с M2, `roundlyd.exe` сравнивает текущие `build + UBR` с таблицей `profiles/win11_profiles.json`:

- Если сборка ниже минимально поддерживаемой (`< 26100`), стилизовать панель задач запрещено (`allowStyle=0`).
- Если сборка выше максимальной проверенной в `profiles/win11_profiles.json`, `RoundlyTAP.dll` запускается в **режиме наблюдения (`observe=1`)**:
  - TAP обходит визуальное дерево XAML и отчитывается демону через `RoleHealth`;
  - стилизация включается только в случае, когда найдены все 4 критичных узла (`critical=15`), и блокируется при отсутствии хотя бы одного критичного узла (`stylingAllowed=0`).

### Как зафиксировать изменённые XAML-узлы на новой сборке Windows 11

1. Включите Roundly или соберите диагностический архив через страницу **Система** в `Roundly.Settings.exe`.
2. Изучите `roundlyd.log` на предмет строк `TAP RoleHealth`:
   - `found=...` (битовая маска найденных ролей);
   - `critical=15` (ожидаемый минимум: `1 | 2 | 4 | 8`);
   - `nodes=...` (количество распознанных узлов дерева XAML).
3. Если один из критичных битов отсутствует (значение `found & 15 != 15`), проверьте живое дерево XAML панели задач (`Taskbar.TaskbarFrame` и `SystemTray.NotificationAreaOverflow`) с помощью WinUI / Visual Diagnostics или XAML inspector и запишите новые значения `Type`, `x:Name` и `AutomationId`.

## 3. Обновление `profiles/win11_profiles.json`

1. Откройте [`profiles/win11_profiles.json`](../profiles/win11_profiles.json).
2. Добавьте новый объект профиля или скорректируйте верхнюю границу `maxBuild` / `maxUbr`:
   - `id`: короткий ASCII-идентификатор (например, `win11-26h2-qfe`);
   - `minBuild`, `minUbr`, `maxBuild`, `maxUbr`: точный диапазон проверенных сборок без перекрытий;
   - `flags`: побитовая комбинация флагов (`kProfileFlagAllowStyleOnHealthy` и др.);
   - `selectors`: правила `Type#Name`, `>`, `>>`, `[AutomationId=...]` / `[AutomationId^=...]`.
3. Добавьте модульный тест граничных значений `build + UBR` и новых селекторов в `tests/daemon_tests/daemon_tests.cpp` и `tests/tap_tests/tap_tests.cpp`.
4. Прогоните полную проверку:
   ```powershell
   powershell -ExecutionPolicy Bypass -File .\scripts\build_all.ps1 -RunTests
   powershell -ExecutionPolicy Bypass -File .\scripts\perf_gate.ps1 -SkipBuild -IdleSeconds 5
   powershell -ExecutionPolicy Bypass -File .\scripts\live_soak.ps1 -IdleSeconds 15
   ```

## 4. Механизм восстановления для пользователей (Safe Mode и ResetTaskbar)

Если обновление Windows 11 изменило XAML-узлы критическим образом и привело к сбою `explorer.exe`:

1. **Автоматический Safe Mode:** `roundlyd.exe` фиксирует маркер `injecting.marker` перед вызовом `InitializeXamlDiagnosticsEx`. При падении `explorer.exe` без получения `TapHeartbeat` демон проверяет журнал Windows `Application` (Event ID `1000`) на упоминание `RoundlyTAP*` и при 2 подтверждённых падениях за 60 секунд переходит в `safe_mode.flag`, полностью отключая инъекцию TAP до вмешательства пользователя.
2. **Автооткат в TAP:** при потере процесса `roundlyd.exe` фоновый наблюдатель внутри `RoundlyTAP.dll` в течение < 1 секунды откатывает `PropertyRollbackJournal` в LIFO-порядке, удаляет кастомные визуалы Composition и снимает `SetWindowRgn(hwnd, nullptr, TRUE)`.
3. **Ручной сброс пользователем:**
   - через меню значка в трее: **Сбросить вид** (отправляет `ResetTaskbar`) и **Выйти из безопасного режима** (после обновления Roundly);
   - через приложение настроек: страница **Система** (кнопки аварийного сброса и экспорта диагностического ZIP-архива без персональных путей).

## 5. Выпуск хотфикса

1. Обновите версию в файле `VERSION` (например, `1.0.1.0`) и добавьте записи в манифесты `packaging/winget/`.
2. После прохождения всех тестов и живого прогона создайте тег `v1.0.1.0`:
   - workflow [`.github/workflows/ci.yml`](../.github/workflows/ci.yml) соберёт пакеты `.msix`, `.appxsym` и `_portable.zip` для `x64` и `arm64`, сформирует единый `SHA256SUMS.txt` и создаст GitHub Release;
   - обновите хеши `InstallerSha256` в `packaging/winget/` по `SHA256SUMS.txt` и откройте PR в `microsoft/winget-pkgs`;
   - при наличии изменений кода или манифеста загрузите обновленный `.msix` и `.appxsym` в Microsoft Partner Center.
