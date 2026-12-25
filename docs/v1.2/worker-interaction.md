# Worker: ввод, готовность и планирование кадров

## Решение

Worker хранит указатель и идентичность активной поверхности отдельно от временного motion-плана. Событие без LayoutUpdate меняет цель, устанавливает `SetCursor` и делает кадр доступным сразу. Планировщик объединяет motion, pointer, style, source, crossfade и готовность в один ближайший QPC-срок. После завершения работы worker ждёт `INFINITE` и не выводит неподвижный hover.

Реализация находится в `src/render/render_worker_main.cpp` и `src/render/motion_scheduler.h`. Чистые регрессии находятся в `tests/render_tests/worker_motion_cases.h`.

## Контракты с парой D2 и stream D

- Потребитель фаз использует `MotionPointerMailbox::take_batch`: до 8 событий FIFO за одну обработку. Соседние `Move` объединяет производитель; `Down`, `Up`, `Leave`, `Cancel`, `CaptureLost` остаются барьерами.
- Локальная цель и веса рассчитывает `MotionLocalPointerState`. S2 добавляет проверку `epoch/generation/QPC` и откладывает указатель будущего поколения до подтверждения планом.
- Первая готовность использует `SourceSwitchState`: `Prepare` -> успешный первый `Present` корректного кадра -> `Ready` с теми же `monitorKey/epoch/generation/transitionId` -> 150 мс смешивания. До `Ready` источник, поверхность и геометрия должны совпадать с проверенным снимком кадра. Таймаут 500 мс считается от `Prepare`; если переход ещё не завершён по таймауту отсутствия `Prepare`, поздний `Prepare` начинает собственный бюджет. Поздний `Ready` не переключает источник.
- `MotionSampler` отдаёт per-record `progress`, `presence`, `delayMs`, `durationMs`, `curve`. Worker не пересчитывает эти кривые и подставляет `presence` в `ShapeVisualState`.
- Worker передаёт `preferCommittedFrom=true`: новая генерация начинает геометрию с закоммиченного `r.from`. Zero-delta Move/Dissolve остаётся статическим barrier только у плана, где все записи статичны, поэтому prior по токену или unique role не морфит силуэт обратно к промежуточному кадру. Смешанный план не обходит `plan_same_target`: повтор того же target с новым `transitionId` сохраняет часы движущихся записей.
- S4 предоставляет `SetCursor`, `ClearPointerPosition`, `SetShapes(..., ShapeVisualState*)` и `SetExternalGlintActive`. Worker не меняет общие заголовки.

## MonitorPipeline

`MonitorPipeline` разделяет состояние на четыре группы:

1. Постоянное: последняя принятая позиция, `valid`, цели `hovered/held/pressed`, QPC, веса, идентичность активной поверхности, фактический источник кадра.
2. Временное: `MotionSampler`, текущий sample, флаг готовности и срок плана.
3. Планирование: `WorkerDeadlineSet` содержит независимые сроки motion, pointer, style, source, crossfade, ready-timeout и frame-gate.
4. Отрисовка: `dirtyFlags`, частота монитора, время последнего `Present`, владелец блика.

Hit-test использует ту же SDF-форму, что и шейдер: радиус, `squircleExp`, группы и стабильный порядок. Зазор, тень и `Remove` не становятся целью. `Down` фиксирует исходную цель. `Move` не переносит удержание на соседа; выход гасит press, возврат до `Up` восстанавливает его только на исходной цели. `Leave`, `Cancel`, `CaptureLost` и удаление цели снимают удержание.

Быстрая пара `Down -> Up` без наблюдавшегося кадра сохраняет короткий импульс на той же видимой цели. `Cancel` и `CaptureLost` отменяют импульс немедленно.

## Кадр и простой

- Частота шага берётся из `EnumDisplaySettingsW` для монитора. Период QPC вычисляется как `round(qpcHz / refreshHz)` без фиксированных 8 мс.
- Просроченный такт пропускается: следующий срок равен `now + period`, погони за пропущенными кадрами нет.
- В одном проходе обновляются plan sample, style, pointer, source/crossfade и затем выполняется не более одного `Present` на монитор.
- Первый кадр после `Prepare` не ждёт refresh-gate: клиент уже ждёт `Ready` на том же IPC-соединении. Обычные motion-кадры сохраняют период монитора.
- `WorkerReadyFrameSnapshot` фиксирует handle поверхности, ревизию layout, размеры, число фигур, поколение источника и состояние подготовки. `PresentPipeline` сравнивает снимок до и после `RenderFrame`; `Ready` разрешён только для валидного и неизменившегося снимка. Срок 500 мс, `lastPresentQpc` и начало смешивания фиксируются по свежему `worker_qpc_now()` после возврата `RenderFrame`.
- Для T2/T3 нужен готовый backdrop: `wp.srv` и `wp.blurredSrv`, `prepPending=false`, актуальное поколение источника и непрозрачный доверенный источник. `Transparent` и `SyntheticFallback` не дают `Ready`. Для WGC отдельно требуется `hasLiveBackdrop`, который выставляется только после успешного `TryUpdateLatestFrame`; одного источника `WgcWindow` недостаточно.
- Если источник или геометрия не готовы, worker не делает новый `Present`: остаётся предыдущий пригодный кадр, а до передачи поверхности T1 остаётся видимым. Через 500 мс после `Prepare` отправляется `Failed`.
- Ошибка первого `Present` сразу завершает переход состоянием `Failed` и не отправляет `Ready`. Отказ без device lost не закрывает worker.
- `SetLayoutFrame` может записать свой cursor snapshot. Worker после него заново применяет более свежую позицию и, при активном плане, текущий sample.
- Финальный кадр использует последний чистый `layoutFrame`. `WorkerMotionFinalFrame` остаётся взведённым до успешного `Present`, поэтому истёкший план не может очистить pending Ready раньше кадра. После Present sampler и срок очищаются, а идентичность плана остаётся для проверки поздних `Ready/Released`.
- Неподвижный hover не создаёт новых кадров. После settle все сроки равны нулю, `ComputeWaitTimeoutMs` возвращает `INFINITE`.
- `LayoutUpdate` и `SetMonitorAppearance` обновляют layout/backdrop, помечают pipeline dirty и отвечают `Ack` без синхронного Present. Кадр выводит основной цикл. Синхронный Present в IPC-обработчике мог блокировать dispatch-очередь daemon на 60-250 мс и задерживать доставку `Ready`.
- `SurfaceState Released` для уже вытесненного перехода (epoch меньше либо generation не больше текущей) получает idempotent `Ack` без изменения активной поверхности. Ошибка на таком `Released` раньше запускала `note_delivery_failure` в daemon и отключала motion-каналы до следующего apply.

## Блик и источник

- T1 владеет внешним бликом. T2 при подготовке гасит динамический блик, после первого `Ready` разрешает только статический свет, после 150 мс смешивания включает единственный шейдерный блик.
- `SetExternalGlintActive` вызывается только при смене владельца. Непрерывные `hover/press/parallax` записываются после смены владельца и не округляются.
- Фактический источник логируется без имён окон и путей: `FrameSourceChanged ... source=wallpaper|wgc-window|solid-fallback|synthetic-fallback|transparent`.
- Переполнение T3 или отсутствие валидного кадра возвращает обои с соответствующей диагностикой. Имя PNG и tier не считаются доказательством WGC.

## Обои и стиль

- Wallpaper crossfade переведён с `GetTickCount64` на QPC и участвует в общем ближайшем сроке.
- При прерывании crossfade worker не захватывает уже освещённый видимый кадр как сырой фон. Он делает атомарную подстановку нового сырого фона и пишет `Wallpaper crossfade interrupted; atomic raw-backdrop fallback`. Это исключает двойное освещение; плавный raw-blend A->B->C остаётся задачей stream D.
- Для Liquid 6/7 config-путь интерполирует непрерывные параметры материала и tint за 160 мс по `S(t)`. Enum и tier остаются дискретными. Другая модель материала применяется атомарно.
- Daemon appearance в этой итерации применяется атомарно: `SetAppearance` содержит готовый resolved-набор, поэтому интерполяция payload должна согласовываться с D2/S4 отдельно.

## Подготовка обоев и готовность

- `WallpaperPrepScheduler::CompletionEvent` участвует в ожидании IPC-чтения наряду с stop-event и ближайшим сроком worker. Завершение подготовки не ждёт таймаута sockets 1000 мс и не теряет частично прочитанное IPC-сообщение.
- `ProcessCompletedPreps` после применения нового backdrop гарантированно обновляет фактический источник независимо от ожидающего `Prepare`. Crossfade-ветка для этого вызывает `RefreshBackdropAndRender(..., false)` без синхронного Present; ветки без crossfade уже обновили источник через обычный refresh. Crossfade сохраняется, для T3 заново выбирается WGC или fallback. Затем основной цикл делает первый `Present` вне refresh-gate и отправляет `Ready` только после проверки снимка.
- Resize или `LayoutUpdate` во время `Prepare` увеличивает `layoutRevision` и делает старую геометрию недействительной. Ожидающий `Prepare` сохраняет идентичность перехода, а старый motion sampler очищается, чтобы первый `Ready` использовал новый layout.
- Ближайший срок подготовки и ready-timeout включён в `ComputeWaitTimeoutMs`. Поэтому `Failed` отправляется на границе 500 мс, даже если клиент не присылает новые сообщения.
- `WAIT_TIMEOUT` от ближайшего срока worker трактуется как `Timer` без повторной проверки `GetTickCount64`: у коротких сроков 1..15 мс системные тики могут не измениться, а повторная проверка ошибочно разрывала IPC.

Тестовые режимы worker `--test-defer-initial-prep`, `--test-wallpaper-path`, `--test-ready-present-failure` и `--test-ready-present-delay-ms` задают воспроизводимый cold start без зависимости от реальных обоев и задержек GPU upload.

## Проверки

Изолированный harness без D3D и Explorer:

```powershell
$vcvars = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
cmd /c "`"$vcvars`" >nul && cl /nologo /std:c++20 /EHsc /DNOMINMAX /DWIN32_LEAN_AND_MEAN /I src\shared /I src\render /I tests\render_tests %TEMP%\roundly-v13\agents\worker_motion_harness.cpp /Fe:%TEMP%\roundly-v13\agents\worker_motion_harness.exe"
& %TEMP%\roundly-v13\agents\worker_motion_harness.exe
```

Синтаксическая компиляция worker:

```powershell
cmd /c "`"$vcvars`" >nul && cl /nologo /std:c++20 /EHsc /DNOMINMAX /DWIN32_LEAN_AND_MEAN /c src\render\render_worker_main.cpp /I src\shared /I src\render /I src\log /Fo:%TEMP%\roundly-v13\agents\render_worker_main.obj"
```

Покрыты:

- `Move -> Down -> Move -> Up -> Leave` без нового layout;
- быстрый `Down -> Up` до кадра, `Cancel`, `CaptureLost`;
- будущее поколение и старый `Up` после нового поколения;
- удаление нажатой цели и gap между кругами;
- переполнение FIFO при `Down`: гарантированная пара `Cancel -> Down`;
- вытеснение wake с повторным взведением;
- 60/120/143 Гц, пропущенный такт, ближайший срок без плана и `INFINITE` после settle;
- единственный владелец динамического блика;
- первый `Ready`, таймаут, duplicate Ready, stale `Released`;
- cold start с задержкой подготовки 200 мс: `Ready` только после применения backdrop;
- тёплый resize без ожидающего `Prepare`: после завершения подготовки новый `Plan/Prepare` получает `Ready` без `Failed`;
- cold start с задержкой 600 мс: `Failed` на границе 500 мс, поздний `Ready` отсутствует;
- отсутствие layout, resize во время `Prepare` и отказ первого `Present`;
- медленный Present 560 мс: `Failed` по времени после Present, `Ready` по метке до RenderFrame отсутствует;
- WGC-снимок без подтверждённого live backdrop невалиден;
- статический no-op план 50 мс для первого T2_Ext Ready: реальные контуры, `from == to`, подтверждение поколения указателя и видимые hover/press;
- статический план с активным prior: default `preferCommittedFrom=false` сохраняет целевой силуэт по точному токену и unique role;
- смешанный Move/Dissolve план с новой transitionId и тем же target не перезапускает движущуюся запись;
- финальный layout остаётся взведённым до успешного Present и не очищает pending Ready;
- Liquid style interpolation и сохранение group/flags в motion sample.

## FIX-T2: диагностика и статическая готовность

Worker принимает статический MotionPlan без специального IPC-типа. План содержит все реальные фигуры с одинаковыми `from` и `to`, поэтому первый кадр не меняет геометрию. После Prepare worker дожидается валидного источника и layout, делает первый Present вне refresh-gate и отправляет Ready с теми же `monitorKey/epoch/generation/transitionId` только после проверки снимка кадра.

В лог добавлены числовые строки `[MOTION]`:

- `Caps recv peer=daemon`;
- `Plan recv key=... epoch=... generation=... transition=... count=... duration=...`;
- `Prepare recv key=... epoch=... generation=... transition=...`;
- `Surface send key=... epoch=... generation=... transition=... state=ready|failed|released`.

Эти строки позволяют отличить отсутствие caps, отклонённый план, отсутствие Prepare и отсутствие первого Present без записи имён окон, путей или HWND.

## FIX-T2-2: duplicate Prepare и границы Ready

Worker уже отклонял повторный Prepare после Ready через `WorkerSurfaceLifecycle::prepare`: `pendingReady_` и `readySent_` не позволяют повторно взвести первый кадр. Регрессия явно проверяет, что duplicate Prepare после Ready не создаёт второй Ready и сохраняет идентичность активной поверхности.

TAP теперь отправляет Prepare только для поверхностного плана. Обычный T1 MotionPlan заканчивается без `SurfaceState Prepare`, поэтому refresh после геометрического перехода не создаёт лишний Ready. Статический план для внешней поверхности остаётся единственным барьером до `TransferSurfaceHandle` и `ApplyTap`.

Диагностические строки worker в штатном сценарии короткие: один Caps, один Plan, один Prepare и один Ready на подтверждённое поколение. Повторный Ready для того же перехода daemon отсекает как `DuplicateReady`.

## Границы доказательства

`build_all.ps1`, `perf_gate.ps1`, GPU readback, PresentMon и live-сцены не запускались. Синтаксическая компиляция не доказывает линковку worker и не заменяет общий прогон интегратора. Визуальная плавность T1/T2 handoff, raw-blend A->B->C и daemon appearance transition остаются на следующий раунд.
