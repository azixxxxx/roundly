# Roundly v1.2. Поток D: согласованное движение и смена материала

Ветка `v1.2/motion-transitions`, база `main@3748a950ebc937298fa107beb103ae612c1b7231`. Ветка поставляет контракты, чистые модули, маршрутизацию демона, поддержку собственных слоёв T1 и тесты. В интеграции `v1.2/integration` адаптеры A, B и D подключены: TAP формирует планы и pointer-события, daemon маршрутизирует сообщения `25..28`, render интерполирует T2 и отвечает состояниями поверхности. Старый peer остаётся на статическом `LayoutUpdate`. Актуальный итог: [INTEGRATION.md](INTEGRATION.md).

## 1. Контракты IPC (сообщения 25-28)

В интеграции код `21` сохранён за FIX-2 `TransferSurfaceCancel`. Motion-сообщения используют свободные коды `25..28`; старые значения `1..20`, `100`, `101` и размеры всех 19 структур не изменены. Все новые структуры используют `#pragma pack(push, 4)` и зеркалированы в C#.

| Сообщение | Код | Полезная нагрузка | Размер, Б |
|---|---:|---|---:|
| `MotionCaps` | 25 | запрос пустой или `RoundlyMotionCapsPayload`; ответ `Ack` + `RoundlyMotionCapsPayload` | 8 |
| `MotionPlan` | 26 | `RoundlyMotionPlanHeader` + `count` записей `RoundlyMotionPlanRecord` | 40 + 80 × count |
| `MotionPointer` | 27 | `RoundlyMotionPointerPayload` | 32 |
| `SurfaceState` | 28 | `RoundlySurfaceStatePayload` | 24 |

Смещения ключевых полей: `RoundlyMotionPlanHeader.transitionId = 24`, `startQpc = 32`; `RoundlyMotionPlanRecord.role = 8`, `from = 16`, `to = 48`; `RoundlyMotionPointerPayload.qpc = 24`; `RoundlySurfaceStatePayload.transitionId = 16`.

Правила валидации в `src/shared/roundly_motion.h`:

- Caps: `version = 1`, только известные флаги `plan`, `pointer`, `surface`.
- Plan: `monitorKey`, `epoch`, `generation`, `transitionId` не нулевые; `durationMs` в диапазоне 1-2000; `count ≤ 64`; только известные флаги; точная длина `40 + 80 × count`; координаты конечны; `w`, `h`, `cornerRadius`, `squircleExp` не отрицательны; `role` и `action` в допустимых enum; токен не нулевой. Максимальная длина плана 5 160 Б при лимите IPC 1 МиБ.
- Pointer: конечные `xPx`, `yPx`; фаза `Move/Down/Up/Leave/Cancel/CaptureLost`; монитор, эпоха и поколение не нулевые.
- SurfaceState: состояние `Prepare/Ready/Released/Failed`; монитор, эпоха, поколение и `transitionId` не нулевые.
- `token` непрозрачен и уникален внутри эпохи. XAML, указатели и нативные дескрипторы кнопок через границу процессов не передаются.

Настройки C# (`NativeStructs.cs`) содержат зеркальные типы, размеры и смещения. Отдельный `VerifyMotionStructSizes()` проверяет 5 новых структур и не меняет `VerifyStructSizes()` (19/19), поэтому существующие ABI-проверки и `perf_gate` сохраняют прежний контракт. `IpcClient` не подписан на поток кадров.

## 2. Чистые модули движения

`src/shared/roundly_motion.h`:

- `motion_interpolate_shape` интерполирует центр, полуразмеры, радиус и показатель суперэллипса до вычисления SDF. Прогресс монотонный, результат не выходит за прямоугольник между `from` и `to`.
- `motion_ease_out_cubic` задаёт затухание без перелёта. При перенаправлении `MotionSampler` берёт текущую позицию из активного плана, ограничивает стартовую скорость `6 px/мс × durationMs` и отклоняет повторную доставку той же тройки `(epoch, generation, transitionId)`.
- Подложка: масштаб 0,94 → 1 и прозрачность 0 → 1 за 140-180 мс (по умолчанию 160 мс). Stagger 18-24 мс на элемент, суммарно не более 72 мс.
- Нажатие: масштаб блика до 0,96 за 60-80 мс, отражение −20% (`kMotionPressReflectionGain = 0.8`). Сброс выполняет вызывающая сторона на `Released`, `Canceled`, `CaptureLost`, уходе и удалении.
- Hover: пружина с damping 0,82-0,90 и периодом 180-220 мс, цель 1,06, выход 120-160 мс. Значения ограничиваются `motion_hover_spring_clamped`.
- Смешивание цвета идёт в линейном пространстве sRGB через `motion_mix_color_linear`.
- `select_highlight_source` выбирает ровно один источник блика: WUC или шейдер, никогда оба.
- `match_motion_shapes` сопоставляет split/merge по роли и перекрытию. Пересечение разных ролей запрещено (зазор Apps/System защищён), близкие альтернативы дают `Dissolve` вместо морфа.
- `MotionPointerMailbox`: одна последняя координата на монитор, одно пробуждение при переходе пустой очереди в непустую, `stop()` прекращает приём при выходе.
- `SourceSwitchState`: `Prepare → Ready` только после первого корректного кадра, затем смешивание 120-180 мс. Поздний или чужой `Ready`, а также `Failed` не переключают источник, старый T1 остаётся видимым. `source_blend_premultiplied` сохраняет сумму альф на крае, провал прозрачности исключён.

`src/render/motion_scheduler.h`:

- `motion_scheduler_timeout_ms` возвращает `INFINITE` без активного движения, 0 для просроченного срока и округлённое ожидание для активного.
- `motion_scheduler_next_deadline` пропускает все пропущенные сроки и ставит следующий кадр от текущего времени, без очереди догоняющих `Present`.
- `compute_motion_cadence_stats` считает среднее, p95, максимум и долю интервалов выше 1,5 периода для офлайн-метрик 120 Гц.

## 3. Демон и TAP

`state_engine.*`:

- `materials_effectively_equal`, `layouts_effectively_equal`, `effective_configs_style_equal` сравнивают вычисленные стили с допуском 1e-4. Равные стили дают ноль перестроений материала.
- `plan_state_motion`: равные стили дают длительность 0; `StartOpen`/`SearchOpen` дают 140 мс (диапазон 120-160); `MaximizedWindow` даёт 200 мс (диапазон 180-220) без пружины; `FullscreenApp`, `BatterySaver`, `HighContrast` и выключенная системная анимация немедленно останавливают декор (`stopDecorations`, `motionAllowed = false`).
- `MotionRouter` хранит возможности каждого звена, порядок `epoch`/`generation`, отклоняет дубли переходов, просроченные планы и планы со сроком старта дальше 5 с. Ошибка или тайм-аут запроса возможностей выключает канал до переподключения, без повторных попыток на каждый кадр. `Ready` принимается только для подготовленного перехода и текущего поколения; повторный или устаревший `Ready` отклоняется. `Released` освобождает поверхность, без него `can_release_surface` возвращает false. Разрыв соединения сбрасывает эпоху и возможности, но сохраняет защиту используемой поверхности до получения `Released`.

`ipc_server.*`:

- Обработчики сообщений 25-28 проверяют точную длину, enum и конечность координат. `MotionCaps` отвечает возможностями демона `plan | pointer | surface`.
- `ipc_client_request` повторяет подключение при кратковременных ошибках именованного канала (`ERROR_PIPE_BUSY`, `ERROR_PIPE_NOT_CONNECTED`, `ERROR_FILE_NOT_FOUND`, `ERROR_NO_DATA`) в пределах прежнего тайм-аута. Это устраняет гонку между принятием клиента и публикацией следующего экземпляра канала.

`main.cpp`:

- Обработчики `onMotionPlan`, `onMotionPointer`, `onSurfaceState` маршрутизируют сообщения через `MotionRouter`. План уходит в worker только при подтверждённых возможностях обоих звеньев, иначе остаётся статический `LayoutUpdate`.
- Указатель проходит через `MotionPointerMailbox`: в очередь диспетчера ставится одно пробуждение на монитор, отправляется последняя координата.
- Возможности запрашиваются при привязке, после перезапуска worker и при смене сессии Explorer. Сброс маршрутизатора и почты выполняется при `ResetTaskbar`, выходе из Safe Mode, перезапуске worker и смене сессии.
- Транспорт использует существующий синхронный `ipc_client_request` (одно сообщение на соединение). Почта ограничивает частоту одним последним указателем на монитор; переход на постоянный канал требует изменения серверов TAP и render и вынесен в интеграционный шаг.

`src/tap/composition_tree.*`:

- `VisualUpdateParams` получил поля `motionOffsetX/Y`, `motionScale`, `motionOpacity`, `motionClipTransition`. Значения по умолчанию сохраняют прежнее поведение.
- `apply_motion_visual` применяет `Offset`, `Scale`, `Opacity` к собственному слою `m_glass` с центром в центре панели; при выключенной анимации останавливает анимации свойств.
- `motionClipTransition` включает явный переход прозрачности 0,94 → 1 за 160 мс при смене пути клипа. Клипом WUC владеет только дерево.
- `set_hover_active` использует `CreateSpringVector3Animation` для масштаба блика (damping 0,86, период 200 мс), сохраняет `ExpressionAnimation` для координаты указателя.
- `set_press_active` сжимает блик до 0,96 за 70 мс и снижает отражение на 20%; `reset_interaction` немедленно снимает блик, пружину и выражение при системных запретах, High Contrast, Battery Saver, уходе и удалении. Ввод не перехватывается, `Handled` не меняется.
- При `kAppearanceHighContrast`, `kAppearanceSaver` или выключенных анимациях эффекты отменяются сразу, статическая индикация фокуса не затрагивается.

## 4. Проверки и результаты офлайн

Команды из корня ветки:

```powershell
pwsh -NoProfile -File .\scripts\build_all.ps1 -Arch x64 -RunTests
pwsh -NoProfile -File .\scripts\perf_gate.ps1 -SkipBuild -Arch x64 -IdleSeconds 15
```

Результаты финального прогона:

- `build_all.ps1 -Arch x64 -RunTests`: exit 0. Contracts 16 440 проверок, 0 ошибок. Render tests: все PASS, 24 SDF avg 0,2775 мс, p95 0,6039 мс. TAP 4 454 проверки, 0 ошибок. Daemon 1 471 проверка, 0 ошибок. Settings 6 920 проверок, 0 ошибок.
- `perf_gate.ps1 -SkipBuild -Arch x64 -IdleSeconds 15`: exit 0, 9/9 PASS. ABI 19/19. Render self-test: strip VRAM 0,94 МБ, bench3 0,339 мс, tier 3. Изолированный render: cycleSingleCore 0,0673%, kernelSingleCore 0,0000%.
- Новые проверки потока: валидация всех четырёх сообщений, точная длина плана, отказ при NaN и неверных enum, round-trip IPC через именованный канал, отказ неверной длины, интерполяция и монотонность, перенаправление из текущей позиции без перелёта, ограничение скорости, reject дубля перехода, stagger и границы таймингов, press и hover, сопоставление split/merge и защита ролей, почта указателя, пропуск просроченных сроков, `INFINITE` после затухания, каденция 120 Гц, равенство стилей, политика состояний, порядок поколений, поздний и повторный `Ready`, `Failed` с сохранением T1, `Released` и запрет освобождения без него, сброс соединения.
- Синтетический офлайн-замер `MotionSampler` на 16 фигурах: 0,319-0,367 мкс на выборку (20 000 выборок), порог теста 100 мкс.
- Устойчивость: после исправления повторного подключения канала `roundly_daemon_tests.exe` пройден 40 раз подряд без сбоев.

## 5. PENDING_LIVE

Следующие сценарии требуют выделенного рабочего стола и не выполнялись в параллельном раунде:

1. 30 открытий и 30 закрытий на видимом рабочем столе с синхронной записью и вводом: 0 пустых активных кругов, 0 срезов Start, 0 ложных hit-test; подложка следует за значком не дольше 2 кадров.
2. Непрерывное движение 120 Гц: фактический вывод через DWM или PresentMon, отклик не более 2 кадров, p95 интервала не более 10 мс, доля интервалов выше 1,5 периода менее 1%.
3. 20 холодных и 20 тёплых стартов: процесс → Ping → поверхность → первый корректный кадр; p95 не более 2 с и 1 с; отдельная серия возврата T2.
4. 5 окон по 120 с: сумма daemon + render после затухания менее 0,05% одного ядра, 0 Present и 0 периодических таймеров анимации Roundly.
5. T1 ↔ T2 на реальном worker: PrepareRender, первый корректный кадр, смешивание 120-180 мс, отсутствие провала прозрачности, двойной обводки и второго блика.
6. Start → Search → Escape, maximize/restore, запуск закреплённого и нового приложения, закрытие группы, быстрый разворот, долгий hover, drag через зазор.
7. Профили 26100-26199, 26200-26299, 26300-27999, 28000-29999; DPI 100/125/150/200%, четыре края, RTL, 60/120/143 Гц, несколько мониторов и смешанный DPI.
8. Reduced Motion, High Contrast, Battery Saver, выключенная прозрачность, сон и пробуждение, потеря устройства.
9. Пять прогонов `perf_gate` на свободном GPU против пяти прогонов прогретой базы на том же адаптере.
10. Смешанные версии: новый TAP со старым render, старый TAP с новым render, отсутствие Caps, Error и тайм-аут; проверка, что остаётся статический `LayoutUpdate` без повторов на каждый кадр.

План для координатора: один оператор, последовательно после офлайн PASS. Перед сменой профиля проверить `GetStatus`, сохранить `GetConfig` вне Git, подготовить Safe Mode и `ResetTaskbar`, в `finally` восстановить профиль и сравнить снимок кроме `revision`. Полный `live_soak.ps1` не запускать, `explorer.exe` не завершать.

## 6. Зависимости и открытые вопросы

- A: интеграция завершена. `tap_site.cpp` формирует `MotionPlan`, отправляет `MotionPointer` и `SurfaceState Released`, передаёт выборку в `composition_tree` (`motionOffset/Scale/Opacity/ClipTransition`).
- B: интеграция завершена. `render_worker_main.cpp` обрабатывает сообщения `25..28`, интерполирует фигуры T2 до SDF, ждёт DXGI и просыпается по сроку из `motion_scheduler.h`.
- C: интеграция завершена. `motionOptics` подключён в cbuffer 288 Б; `select_highlight_source` исключает двойной блик.
- E: по умолчанию выключен. Подключение отложено: нет надёжного события идентификации кнопки и подтверждённого запуска.
- Транспорт демона остаётся синхронным: одно сообщение на соединение. Почта указателя ограничивает поток одним последним значением на монитор. Постоянный канал требует изменений серверов TAP и render и вынесен в отдельный шаг.

## 7. v1.3 Liquid Glass: FIFO фаз, router, шкала QPC, локальные action/presence (D2)

Ветка `v1.3/liquid-glass`, база `3da1c6d`. Wire-форматы, opcodes 21/25..28, размеры 8/40/80/32/24 Б, `VERSION` и пороги `perf_gate` не менялись. Ниже согласованные интерфейсы для потребителей S2 (worker) и S3 (TAP/preview), а также изменения daemon.

### 7.1. `MotionPointerMailbox` (shared FIFO)

- `kMaxEventsPerMonitor = 32`, `kMaxDrainPerWake = 8`.
- `post(p)`: валидирует payload; игнорирует всё кроме `Down`, пока слот ждёт нового `Down` после переполнения. Соседние `Move` для одного `monitorKey/epoch/generation` сливаются в один; `Down`, `Up`, `Leave`, `Cancel`, `CaptureLost`, а также `Move` с другой эпохой/поколением являются барьерами и не сливаются. Возвращает `true` только при взводе нового wake (переход `wakeQueued false -> true`), включая coalesce после вытесненного wake.
- Переполнение 32: удаляется промежуточный `Move` (начиная со второго элемента); если `Move` нет, очередь очищается, гарантированно ставится `Cancel` (координаты 0,0), слот переходит в `awaitingDown` и принимает только новый `Down` (он добавляется после `Cancel`). `overflow_count()`, `dropped_count(monitor)`.
- `take_batch(monitor, out, capacity)`: FIFO-выгрузка до `capacity` событий. При опустошении `wakeQueued=false`; при остатке `wakeQueued` остаётся взведённым, вызывающий под той же блокировкой ставит один wake.
- `rearm_wake(monitor)` сохраняет семантику VD05 (вытеснение wake очередью диспетчера): снимает `wakeQueued` и возвращает `true`, если очередь не пуста.
- `drop_monitor(monitor)`: разрыв соединения/ошибка доставки; очередь и `awaitingDown` сбрасываются, старые `Down/Up` не переносятся в новую сессию. `reset()` сбрасывает все слоты и `wake_count`; `stop()` прекращает приём.
- `take_latest(monitor, out)` оставлен как совместимый попа одного FIFO-элемента (для старых тестов/вызовов). Потребителям TAP (S3) и daemon следует использовать `take_batch`.
- Daemon (`main.cpp`, `ForwardMotionPointer`): под `stateMutex_` выгружает до 8 событий, при остатке под той же блокировкой ставит один wake (очередь диспетчера дедуплицирует wake по `monitorKey`), IPC отправляет вне блокировки; при ошибке доставки вызывает `note_delivery_failure(Render)` и `drop_monitor`. При смене `resetEpoch` отправка прерывается.

### 7.2. Router и поверхность (`state_engine.*`)

- `MotionMonitorState` хранит независимо от плана: `hasPointer/pointerEpoch/pointerGeneration/lastPointerQpc`, `pressActive/pressEpoch/pressGeneration`, `prepareQpc`, `hasRetiredSurface/retiredTransitionId`, `releasedTransitionId` и ограниченную по эпохе историю `releasedTransitionIds`. История отделяет завершение retired-поверхности от состояния текущей активной/подготовляемой поверхности.
- `route_pointer`: разрешает начальную валидную пару на статическом layout до плана; отсекает устаревший QPC (`StaleQpc`), будущую эпоху (`FutureEpoch`), будущее поколение до подтверждения планом (`FutureGeneration`), устаревшее поколение (`StaleGeneration`); `Up` без принятого `Down` или от другого поколения/эпохи отклоняется (`StalePress`). `Down` фиксирует нажатие, `Up/Leave/Cancel/CaptureLost` снимают. Новый план с другой эпохой/поколением сбрасывает нажатие; старый `Up` к новой цели не применяется. `reset_connection` сбрасывает указатель/нажатие, сохраняя защиту используемой поверхности до `Released`.
- `route_plan` использует полную длительность плана с учётом stagger (`motion_plan_deadline_with_records_qpc`). Закрытие плана новым поколением не уничтожает `readyTransitionId/surfaceInUse` активной поверхности.
- `note_surface_prepare(..., nowQpc=0)` и `route_surface_state(state, nowQpc=0, qpcHz)`: `Prepare` требует совпадающий план; `Ready` требует подготовку той же тройки `monitorKey/epoch/generation/transitionId`; при `nowQpc != 0` подготовка старше 500 мс истекает (`PrepareTimeout`), поздний `Ready` отклоняется, старая поверхность/доступный T1 остаются. `Failed` во время подготовки очищает подготовку, не трогая активную поверхность.
- `Ready` новой поверхности переводит прежнюю в `retiredTransitionId`, если она ещё не отпущена. `Released` retired-поверхности принимается после последнего использования, не меняет release-состояние текущей активной/подготовляемой поверхности и не пересылается в render (`forward=false`): worker уже переключил активный transition id, а его idempotent `Ack` на вытесненный `Released` страхует от ложного `note_delivery_failure`.
- `Released` активной B во время `Prepare` C завершает только B и оставляет C подготовленной. `Ready` C принимается, B остаётся releasable. `Released` подготовленной поверхности запрещает её поздний `Ready`. Проверки `Prepare`/`Ready` используют идентификатор отпущенной поверхности, а не общий флаг `surfaceReleased`.
- Повторный `Released` получает `accepted=true`, `forward=false` без изменения состояния. `can_release_surface` проверяет ограниченную историю отпущенных идентификаторов и не разрешает освобождение текущей поверхности без её `Released`.
- `DaemonDispatchQueue`: `ForwardMotionPointer` дедуплицируется по `monitorKey` (один wake на монитор), при вытеснении сохраняется `rearm_wake`.

### 7.3. Временная шкала, кривые и sampler (`roundly_motion.h`)

- `motion_ease_smoothstep(t)=t^2(3-2t)`, `motion_ease_out_cubic(t)=1-(1-t)^3`, `MotionCurve {EaseOutCubic, Smoothstep}`, `motion_apply_curve`.
- `motion_qpc_progress(now, start, delayQpc, durationQpc)` - единая шкала `t=clamp((QPC-start-delay)/duration,0,1)` без переполнений, точные 0 и 1; реальная частота `QueryPerformanceFrequency` передаётся вызывающим (`qpcHz_` в daemon).
- `motion_record_delay_ms(action, appearOrderIndex, from, to)`: `Appear` - `min(20*i,72)` мс в порядке записей (визуальный порядок задаёт TAP, включая RTL); уже показанный глиф (`from == to`) - 0. Остальные действия - 0.
- `motion_record_duration_ms(action, from, to, headerDurationMs)`: `Appear` 160, `Remove` 90, `Move` = `header.durationMs`, `Morph` расширение 200 / сжатие 160 / равный размер 160, `Dissolve` 160.
- `motion_record_curve`: `Appear/Move` E, `Remove/Dissolve` S, `Morph` расширение E, сжатие S.
- `motion_plan_total_duration_ms` / `motion_plan_deadline_with_records_qpc`: полная длительность `max(delay + duration)` по записям; при `count == 0` - `header.durationMs`.
- `MotionSampledShape` расширен полями `presence`, `fromPresence`, `delayMs`, `durationMs`, `curve`. `MotionSampler::submit`: повтор той же цели (тот же monitor/epoch и совпадающие token/role/action/to) не перезапускает часы; при перенаправлении стартует с видимой геометрии и `presence`; точный endpoint (`shape == to`, `presence` 1/0) при `t >= 1`; скорость ограничена по длительности записи. `sample_at` использует `motion_qpc_progress` по каждой записи (stagger учитывается), `active/next_deadline_qpc` - по полной длительности плана.
- `motion_action_presence_from(action, fromPresence, progress)`: `Appear p=from+(1-from)*E(t)`, `Remove p=from*(1-S(t))`, остальные 1. `motion_presence_coverage(p, hasGlyph)`: при глифе 1, иначе `S(0, 0.15, p)`.

### 7.4. Политика состояний и `source_switch`

- `motion_state_transition_policy(previousState, activeState, styleChanged, animations, batterySaver, highContrast, fullscreenApp, transparencyEnabled)`: `stopDecorations` для Fullscreen/BatterySaver/HighContrast/animations off/transparency off; при равенстве стилей 0; `StartOpen/SearchOpen` 140 мс S (приоритет при совпадении), `MaximizedWindow` и restore из `MaximizedWindow` 200 мс S, остальные 160 мс S; пружина не используется. `plan_state_motion` делегирует в этот helper; `StateMotionPlan` получил `useSmoothstep`, `delayMs`.
- `SourceSwitchState` хранит `prepareStartQpc`; `source_switch_on_ready(..., nowQpc, qpcHz)` и `source_switch_sample` учитывают тайм-аут подготовки 500 мс (`kMotionSourcePrepareTimeoutMs`): по истечении - `Failed`, старый T1 полностью видим, поздний `Ready` отклоняется. `source_switch_on_device_lost` завершает Preparing/Ready/Blending в `Failed`. Смешивание после `Ready` линейное, 150 мс (120..180), `SourceBlendSample.active` истинен на Preparing/Ready/Blending.

### 7.5. Локальный helper для worker/preview

- `motion_shape_contains_point` повторяет `GlassRenderer::HitTestShape` (rounded rect + squircle, `radius/exp`); `motion_hit_test_shapes` / `motion_select_target_token` идут в обратном порядке отрисовки (последний в массиве - верхний), исключают `visible=false`, `ready=false`, `MotionAction::Remove`, `presence<=0.0001`, зазор и тень (проверяется только контур). Для Docked непрерывная подложка (`Background`) является валидной целью в зазоре между дочерними фигурами.
- `MotionLocalPointerState` (алиас `MotionLocalTarget = MotionHitShape`): `set_qpc_frequency`, `set_motion_allowed`, `on_phase`, `sample(now, targets, count) -> MotionLocalSample`, `active`, `next_deadline_qpc`, `consume_dirty`. `MotionLocalSample` отдаёт `hoverToken/hover`, `hoverLeavingToken/hoverLeaving` (выход 140 мс E), `pressToken/press`, `heldToken`, `impulse`, `active`, `nextDeadlineQpc`; `motion_local_weights_for_token` раскладывает веса на токен.
- Hover: пружина 200 мс (`motion_spring_response`, ζ=0,86, период 200 мс), выход 140 мс E, повтор той же цели не перезапускает пружину. Press: 70 мс E вниз, 130 мс E к 0; `Down` фиксирует цель, `Move` не снимает удержание и не переносит press на соседа; выход за цель гасит press, возврат до `Up` восстанавливает его только на исходной цели; `Up` снимает press и пересчитывает hover. `Leave` снимает удержание, `Cancel/CaptureLost` и удаление/неготовность цели очищают состояние сразу. Быстрый `Down->Up` до кадра даёт один короткий импульс на той же цели (`impulse=true`, минимальная амплитуда 0,15 при нулевом времени); `Cancel` импульса не даёт. Запрет движения/системные ограничения немедленно обнуляют hover/press, `active=false`, `nextDeadlineQpc=0`.
- Интеграция S2: при смене поколения/эпохи worker вызывает `reset()` (или `set_motion_allowed(false)` при запрете), передаёт `ShapeVisualState.hover/press` из sample по токенам, `presence` берёт из `MotionSampledShape.presence`, покрытие - `motion_presence_coverage`. Preview (S4) использует те же helper'ы с QPC из DLL.

### 7.6. Проверка D2

Команды и результаты (изолированная сборка daemon-тестов вне репозитория, без `build_all`/`perf_gate`, т.к. общую сборку выполняет интегратор; CMake-переконфигурация в общем `build/x64-release` в этот момент упиралась в параллельную правку `roundly_glass.hlsl` другим исполнителем):

- `cl /std:c++20 ... daemon_tests.cpp state_engine.cpp ...` - exit 0; `roundly_daemon_tests.exe` - exit 0, `2333 passed, 0 failed` (было `1970 passed, 0 failed` на базе).
- `cl /c ... src/daemon/main.cpp` - exit 0 без предупреждений в зоне D2.
- Покрыто тестами: FIFO-слияние/барьеры, выгрузка 8 + остаток, гонка wake/вытеснение, переполнение 32 с удалением промежуточного Move и сценарием `Cancel` + ожидание `Down`, два монитора, `drop_monitor`/reconnect/stop, router (начальная пара до плана, `StaleQpc`, `FutureGeneration/FutureEpoch`, сброс press, старый `Up`, mixed peers, surface timeout 500 мс, поздний `Ready`, `Failed`, retired surface `Released`, R13-04 (поздний `Released` A во время `Prepare` C, `Released` активной B во время `Prepare` C, повтор `Released`, дубликат `Prepare` B после освобождения A, запрет `Ready` отпущенной подготовленной поверхности)), временная шкала 3/10/24 МГц, кривые E/S, stagger/endpoint/presence, повтор той же цели, retarget из видимого presence, Remove 90 мс, Morph expand/compress, Dissolve, политика состояний (приоритет нескольких сигналов в одном такте, restore 200 мс, запрещённые состояния High Contrast/Transparency off/animations off/Fullscreen/BatterySaver), `source_switch` (timeout, поздний Ready, линейный бленд 150 мс, device lost), hit-test (контур, squircle, зазор, тень, Remove, not-ready, порядок, Docked), локальный helper (hover/press/hold/retarget/возврат/Up/Leave/Cancel/CaptureLost/удаление цели/импульс/запрет движения).
- Контрпример пары: остановить layout (нет плана) -> начальная пара указателя и короткий клик дают импульс локального helper без `LayoutUpdate`; смена tier (`source_switch_begin/on_ready/sample` 150 мс, timeout 500 мс оставляет T1; план нового поколения сбрасывает press и отклоняет старый `Up`); повтор при запрете движения (High Contrast/animations off/transparency off) - `plan_state_motion` возвращает `stopDecorations=true`, `motionAllowed=false`, `durationMs=0`, локальный helper обнуляет hover/press и не создаёт импульс.

Остаточные риски и live-пункты: реальный foreground и приоритет сигналов на живом Explorer, фактический кадр T1↔T2 на worker, реальная частота QPC на стенде и латентность IPC-очереди (синхронный транспорт daemon), интеграция `take_batch` в TAP (S3), передача `ShapeVisualState.presence` в worker (S2) и проверка на реальном WGC/DPI/нескольких мониторах остаются на этапы интеграции и live-проверок.

### 7.7. FIX-T2-2: FIFO не голодает, Ready не запускает новый план

Clean-прогон v1.3 показал 9 099 строк `[MOTION]` при нулевых `T2_Ext`. TAP отправлял новый MotionPlan и Prepare на каждый refresh, worker отвечал Ready, а daemon не передавал поверхность. Причина две:

1. Обычный T1 MotionPlan тоже получал Prepare. Ready запускал следующий layout refresh и новый transitionId.
2. `DaemonDispatchQueue::enqueue` заменял `SyncMonitorAnalysis` удалением старой записи и вставкой новой в конец. Каждый LayoutUpdate отодвигал анализ за поток Ready, поэтому `PushMonitorAppearance` и `transfer_surface_for_monitor` не выполнялись.

Контракт изменён без изменения wire-форматов:

- TAP помечает план признаком `prepareSurface`. Prepare отправляется только при наличии внешней поверхности или статического readiness-плана.
- `TapStaticSurfacePlanGate`: один план на монитор/раскладку, после Ready ожидание `TransferSurfaceHandle`/`ApplyTap`, backoff 500 мс и максимум 8 попыток при отсутствии Ready.
- Пока pending/Ready surface не привязана, TAP не создаёт новые поколения motion-плана.
- `TapMotionLogLimiter`: не более 24 строк `[MOTION]` на монитор за 5 с.
- Replaceable job обновляется по месту в FIFO. `SyncMonitorAnalysis` и `PushMonitorAppearance` сохраняют очередь перед повторными layout/Ready.
- Повторный Prepare для уже подготовленного или готового перехода получает Ack без пересылки. Router сохраняет `surfaceReady`, worker сохраняет единственный Ready.

Офлайн-проверка: `roundly_tap_tests` 5 555 проверок, 0 ошибок; `roundly_daemon_tests` 2 338 проверок, 0 ошибок; `roundly_render_tests` PASS, включая `[worker-motion] PASS`. Clean-старт и Liquid Frost 35 / Islands на живом Explorer не запускались.

### 7.8. FIX-T2-3: DPI, устойчивый T2_Ext и L5

Live-прогон v1.3 показал, что `T2_Ext` включался только в clean-старте, а после смены материала или формы уходил в `T2->T1` (361 строка, 76 `SurfaceUnavailable`). Причины и изменения:

- Daemon был DPI-unaware: на 200% DPI ключ монитора из `EnumDisplayMonitors` не совпадал с ключом TAP/worker, `record_wallpaper_analysis` отклонял анализ, поверхность не передавалась. В `wWinMain` добавлен `SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)`, self-check проверяет per-monitor awareness.
- TAP не сообщает `SurfaceUnavailable` при ожидании Ready нового поколения (только при `extSurface == nullptr` или `SourceSwitchPhase::Failed`) и сохраняет последнюю принятую поверхность видимой при подготовке следующего поколения в той же epoch.
- Retired `Released` обрабатывается в daemon (`forward=false`), worker отвечает idempotent `Ack` на вытесненный `Released`.
- Daemon при `NoCaps` повторно запрашивает caps у render; после delivery failure caps переармируются сразу, таймауты `ForwardMotionPlan`/`ForwardSurfaceState` равны 500 мс. `Ready`/`Failed` требуют только TAP caps и доходят до TAP даже при временно сброшенных render caps.
- `TapStaticSurfacePlanGate` переармирует попытки, если ready surface потеряна на том же layout signature; без этого `T2_Ext` навсегда оставался в `T2->T1` после Notepad и повторного `apply`.
- Worker отвечает на `LayoutUpdate`/`SetMonitorAppearance` без синхронного Present, чтобы не блокировать dispatch-очередь.
- `RgnCalculator::compute_window_rgn` сохраняет зазор островов `>= max(minClickPx, 3 DIP, 6 px)`; на 200% DPI физические зазоры HRGN `6/6 px` (L5 проходит при DPI-aware замере).

Проверка: `roundly_tap_tests` 5 560/0, `roundly_daemon_tests` 2 343/0, `roundly_render_tests` PASS, `perf_gate` 9/9 PASS (`avg=0.3519ms`, `p95=0.3607ms`). Live: clean-старт и смены формы дают `T2_Ext`; после двух прогонов Notepad 10/10 состояние автоматически возвращается в `T2_Ext` без `apply`; 9 быстрых `apply` дают финальный `T2_Ext`, `SurfaceUnavailable=0`, `[ERR]=0`, `[FITCHECK] viol=0`; Docked `rgnType=0` на `96x1800`.

### 7.9. FIX-R13-04: `Released` не блокирует новую поверхность

`Released` retired A больше не выставляет общий признак освобождения текущей поверхности. Router хранит ограниченную историю отпущенных `transitionId` и проверяет её по идентификатору. Поэтому поздний `Released` A не мешает `Prepare`/`Ready` C, а дубликат `Prepare` B после освобождения A остаётся Ack-only.

`Released` активной B во время `Prepare` C завершает только B и оставляет C подготовленной. `Ready` C принимается, B остаётся releasable. Повтор `Released` активной, retired или подготовленной поверхности получает `accepted=true`, `forward=false` без изменения состояния. `Ready` отпущенной подготовленной поверхности отклоняется.

Регрессии `test_v13_r13_04_surface_release_isolation` покрывают A→B→C с поздним `Released` A, освобождение активной B во время `Prepare` C, оба порядка освобождения A/B, повтор `Released`, дубликат `Prepare` B и поздний `Ready` отпущенной поверхности. T2 остаётся скрытым до `Ready` C.

Проверка 19.12.2026: целевая сборка `roundly_daemon_tests` exit 0; `roundly_daemon_tests.exe` 2 440 проверок, 0 ошибок; `git diff --check` exit 0. Live не запускался.
