# v1.2 Поток A (anim-sync): наблюдаемость, устойчивая цель, появление и удаление

База: `main@3748a950ebc937298fa107beb103ae612c1b7231`. Ветка: `v1.2/anim-sync`.
Владелец: исполнитель A1. Документ описывает автономную офлайн-часть и границы интеграции с D, B, E.

Статус интеграции: A слит в `v1.2/integration`; решения появления, удаления, HRGN и трассе подключены к TAP. Сквозная проводка движения выполнена совместно с B и D. Актуальный итог: [INTEGRATION.md](INTEGRATION.md).

## 1. Результат автономной части

- Трасса переходов `roundly_transition_trace.h`: кольцевой буфер на 256 событий по 32 байта, только числа и имя стадии, без HWND, текстов, имён окон и XAML-указателей.
- Геометрия по `root/HWND/экземпляр/поколение` в `anim_sync.h`: предыдущая, текущая и целевая рамки, токен экземпляра, обнаружение повторно выданного handle, инвалидация при recycle, удалении, detach и смене root/HWND.
- Жизненный цикл появления и удаления: резерв места сразу, проявление по валидному content-box и видимому глифу за 160 мс, нейтральная общая подложка не дольше 120 мс, безопасный статический вид по тайм-ауту, числовой контур удаления 90 мс без hit-test.
- Компенсация смещения 190 мс с переадресацией из текущего положения без накопления, ограничением по интерактивной области и отменой при несовпадении изображения и области ввода, чужой трансформации, drag или Reduced Motion.
- HRGN guard `RgnCalculator::rgn_within_allowed_bounds`: область попадания не принимается, если выходит за допустимые визуальные границы (фигуры кадра, запас bleed, край Fitts, видимый ShowDesktop).
- FITCHECK дополнен проверкой первого кадра: нарушение пустого активного круга фиксируется в ключе `ff=0|1`.
- Исправлен live-клиент `scripts/live_soak.ps1`: MicaAlt приведён к `#121212`, добавлена сверка сериализованного `GetConfig` (1804 Б), режим `-UseRunningDaemon` для работы через действующий демон без запуска и остановки своего.
- Новый `scripts/trace_transition.ps1`: офлайн-разбор трассы, `-SelfTest`, анализ эталонных CSV и PNG из каталога аудита без записи в него.

## 2. Контракты для соседей

### Трасса

```cpp
roundly::transition_trace().record(
    roundly::TransitionStage::SolverTarget,
    monitorKey, generation, transitionId, qpc, value, roundly::kTraceFlagLocal);
```

Стадии: `LocalXamlMutation`, `LocalLayoutRequest`, `SolverTarget`, `GeometryCommitted`, `HrgnApplied`, `LayoutQueued`, `LayoutSent` (локальные метки TAP), `LayoutReceived`, `RenderPrepare`, `RenderPresent`, `SurfaceReady`, `PointerPhase` (подключают B и D), `RemoveFade` (TAP).
Формат строки: `[TRACE] stage=<имя> mon=<u32> gen=<u32> tid=<u64> qpc=<u64> v=<float> f=<flags>`.
Запрещено добавлять HWND, `AutomationId`, заголовки, имена процессов и любые строки. `TransitionTraceEvent` закреплён `static_assert` на 32 байта.
`transitionId` выдаётся `next_transition_id()` при смене ревизии конфигурации, режима, DPI или поколения дерева для монитора. TAP сбрасывает трассу в лог при `ResetTaskbar` и teardown (`format_tail(64)`), поэтому live-сбор возможен без нового IPC.

### Геометрия и решения для D

- `GeometryStore::update_root(rootH, hwndToken, generation, inputs, nowMs)` вызывается на UI-потоке после solver.
- `GeometryRecord` содержит `token`, `rootH`, `hwndToken`, `handle`, `role`, `fingerprint`, `generation`, `instanceGeneration`, `previous`, `current`, `target`, `hasPrevious`, `present`, `removing`, `newInstance`.
- `fingerprint` считается из type/name/automationId через `hash_node_identity` только внутри процесса и не попадает в трассу.
- `removal_outlines(nowMs)` возвращает только числовые контуры для D; hit-test по ним не строится.
- `RevealTracker::evaluate` и `evaluate_first_frame_entry` поставляют D числовые решения: режим подложки, opacity, scale, `hitTestActive`, тайм-аут, нарушение первого кадра.
- Применение визуальных слоёв, `composition_tree.*`, IPC-маршрутизация и `MotionPlanV1` остаются за D. Ветка A автономно не меняет внешний вид.

### HRGN и FITCHECK

- `rgn_within_allowed_bounds(rgn, input, frame)` проверяет каждый прямоугольник региона через `RGN_DIFF` против объединения фигур кадра с запасом `max(shadowExpandPx, kVisualBleedDips)` и краем Fitts. В TAP регион применяется только при прохождении проверки.
- `FitSettleInput::sampleFirstFrame/firstFrameOk` и `FitSettleDecision::firstFrameViolation` расширяют существующий гейт без изменения старых вызовов (значения по умолчанию сохраняют поведение).

## 3. Тайминги (мс)

| Параметр | Значение | Диапазон предложения |
|---|---:|---|
| Проявление подложки и opacity | 160 | 140-180 |
| Нейтральная общая подложка | 120 | 100-150 |
| Контур удаления | 90 | 80-110 |
| Компенсация смещения | 190 | 160-220 |
| Stagger нового элемента | 20, максимум 72 | 18-24 на элемент |

## 4. Тесты

`tests/tap_tests/tap_tests.cpp`, функция `test_anim_sync_contracts()`:
- кольцо трассы: переполнение, порядок, сброс, многопоточная запись, приватность формата;
- повторное использование handle с другой идентичностью и ролью, удаление и возврат handle, смена HWND/root, detach, лимит 512 записей;
- повтор `423 -> 425 -> 427 -> 423`: токен стабилен, цель равна 423, смещение компенсации затухает в ноль без накопления;
- появление, нейтральная подложка и тайм-аут, подавление анимации, stagger, удаление без hit-test;
- отмена компенсации при несовпадении изображения, чужой трансформации, drag, Reduced Motion; ограничение по bounds;
- первый кадр и расширение FITCHECK;
- HRGN guard на реальном `compute_window_rgn` и отрицательные прямоугольники в зазоре и за окном.

## 5. PENDING_LIVE

Live-проверки запрещены в параллельном раунде. Координатору выполнить на выделенном стенде после офлайн PASS:
1. Снять эталон до изменений: `GetStatus`, `GetConfig` 1804 Б вне Git, Safe Mode и `ResetTaskbar` подготовлены.
2. Запустить `live_soak.ps1 -UseRunningDaemon` либо на выделенном демоне, сохранить `roundlyd.log` и `original_ipc_config.bin`.
3. 30 открытий и 30 закрытий окна на видимом рабочем столе, синхронная запись кадров и ввод; проверить 0 пустых активных кругов, 0 срезов Start, 0 ложных hit-test, отставание подложки не более 2 кадров.
4. Сопоставить `[TRACE]` строки из лога с эталонными `open/close/morph/material.csv` и PNG через `trace_transition.ps1 -TraceFile ... -AnalyzeAudit -AuditDir ...`.
5. Проверить шаг Start 435 -> 413 px, кадры open6-13, close9, повтор 423 -> 425 -> 427 -> 423, DPI 100/125/150/200%, четыре края, RTL, 60/120/143 Гц, несколько мониторов и смешанный DPI.
6. Проверить сон, смену primary, device lost, Reduced Motion, High Contrast, Battery Saver, выключенную прозрачность, Auto/forced и fallback Mica.
7. В `finally` восстановить профиль, сравнить весь `GetConfig` кроме `revision`, проверить отсутствие пустых снимков в логах и отчётах.

## 6. v1.3: routed input, FIFO и реальные контуры

Главный результат этапа: TAP сохраняет порядок фаз указателя и строит план по фактическим `RoundlyLayoutFrame`, а не по прямоугольникам XAML-элементов. Внешняя поверхность становится видимой только после Ready текущего перехода. Failed закрывает переход для позднего Ready той же эпохи и поколения.

### 6.1. Контракты S3

- `TapPointerFifo` хранит до 32 фаз на монитор. Объединяются только соседние Move с одинаковыми `monitorKey`, `epoch`, `generation`. Down, Up, Leave, Cancel и CaptureLost остаются барьерами. Одно пробуждение забирает до 8 записей FIFO; остаток перевзводит wake под той же блокировкой `m_outboundMutex`.
- При переполнении сначала удаляется промежуточный Move. Если промежуточного Move нет, очередь очищается, добавляется Cancel, а новые фазы игнорируются до следующего Down. Это исключает фантомное удержание после потери событий.
- `TapPointerState` хранит идентификатор активного указателя. Move не снимает физическое удержание. Right/Middle button, неосновной указатель и чужой pointer id не создают Down. Leave, Cancel и CaptureLost завершают удержание.
- Координаты вычисляются один раз из `GetCurrentPoint(taskbarFrame)` относительно фактического `BackgroundControl`: `px = hostDip * dpiScale - bgOriginPx`. Для WUC fallback property set используется локальный DIP. Ошибка преобразования даёт Cancel с `(0,0)`; корректный `(0,0)` не считается ошибкой.
- Обработчики регистрируются через `AddHandler(..., handledEventsToo=true)` и снимаются тем же делегатом через `RemoveHandler`. TAP не ставит `Handled`, не захватывает мышь и не наблюдает клавиатуру.
- `TapLayoutSnapshot` хранит реальные `RoundlyShapeRect`, их порядок, `groupId`, `flags` и стабильный токен. Для Docked всегда используется один Background-контур на всю панель. При неготовом глифе контур не получает токен и не попадает в план.
- `motion_sample_to_t1_local_states()` собирает `T1LocalShapeState` параллельно `clipRects`: точное совпадение токена, затем уникальная роль или перекрытие геометрии. `presence` и `scale` берутся из записи конкретной фигуры, поэтому stagger и Remove→Appear не меняют соседей. `hover` и `press` переносит `MotionLocalPointerState` только на токен цели.
- `apply_motion_sample_to_t1_local_states()` включает `vp.useLocalShapeStates` и обнуляет общие `motionOffset/Scale/Opacity`. Старое доминирующее преобразование остаётся fallback только при неполной идентичности фигур. Reduced Motion, High Contrast и Battery Saver переводят локальные состояния в статичный конец без импульсов.
- Если текущие и удаляемые контуры превышают 64 записи, план заменяется одним whole-scene Dissolve. Значки не усекаются.
- `RevealDecision::coverage` и `glyphReady` разделяют безопасное покрытие и художественную alpha. При появлении глифа покрытие сразу равно 1. Для уже показанного глифа stagger равен 0. Возврат Remove→Appear продолжает видимое состояние без повторного старта 0,94.
- `SourceSwitchState` начинается вместе с новым планом, которому нужна внешняя поверхность. Ready принимается только для совпадающих `monitorKey`, `epoch`, `generation`, `transitionId`, фазы Preparing и серийного номера привязки handle. Ветка синтеза перехода по `lastTid == 0` удалена: Ready без Prepare отклоняется. Failed сохраняет tombstone до следующего плана и отклоняет поздний Ready.
- Ready хранится вместе с серийным номером `TransferSurfaceHandle`. Новый handle инвалидирует Ready и ожидаемый Prepare. Сохранение T2 между поколениями разрешено только для той же валидной привязки и epoch без Failed/Released. При уходе на T1 Ready очищается, а старый внешний переход освобождается только после завершения дерева смешивания.

### 6.2. Тестовый хук D3

`tests/tap_tests/tap_tests.cpp` подключает `composition_motion_cases.h`, если файл существует, и вызывает `run_composition_motion_cases()` после тестов S3. Ожидаемый интерфейс заголовка D3: функция `void run_composition_motion_cases()` в области видимости тестового файла, использующая макрос `CHECK`. Это не меняет CMake и не требует отдельного runner.

### 6.3. Проверки и границы

Офлайн-тест `test_v13_motion_adapter()` покрывает FIFO, coalescing, overflow, rearm, два монитора, координаты и `(0,0)`, идентичность указателя, реальные флаги и порядок контуров, стабильные токены, Docked, отсутствие фантомов, fallback выше 64, готовность глифа, Remove→Appear, Failed и поздний Ready во время press. Сценарии R13-05 дополнительно проверяют локальные T1-состояния в порядке `clipRects`, presence 0/50/100%, stagger, hover/press по токену, fallback по роли, нейтральные глобальные поля `vp` и разворот Remove→Appear без скачка к 0,94.

Контрпример ручного перехода: при `pressActive=true` после Failed и позднего Ready модель выдаёт `oldAlpha=1`, `newAlpha=0`, `totalAlpha=1`, `HighlightSource::Wuc`. После Ready нового перехода на середине 150 мс смешивания при alpha двух источников 1 модель выдаёт `oldAlpha=0.5`, `newAlpha=0.5`, `totalAlpha=1`, `HighlightSource::None`. Владелец блика `Shader` включается только после `Settled`. Это проверка состояния и premultiplied-арифметики, не GPU-измерение пикселей.

Live-доставка handled-событий, реальный alpha композитора и владелец блика на DWM остаются `PENDING_LIVE`. Изолированный стенд должен подтвердить I01/I02 и L01..L07 после общей сборки.

### 6.4. FIX-C: Docked, DPI и FITCHECK

- `tap_background_geometry_for_mode()` для Docked берёт размеры HWND и обнуляет origin. Устаревший `BackgroundControl.ActualWidth/ActualHeight` из предыдущего Arrange больше не может уменьшить подложку до `48x1440` при окне `96x1800` и DPI 200%.
- `TapDockedRegionGuard` восстанавливает поведение v1.1 только для Docked: сохранённый оригинальный HRGN удаляется из deduplicator, затем вызывается `SetWindowRgn(nullptr)`. Плавающие режимы продолжают использовать общий `HwndRgnDeduplicator` и его журнал восстановления без изменений.
- Причина live-регрессии: `RgnCalculator::compute_window_rgn()` для Docked возвращает пустой результат, а обновлённый v1.2 deduplicator перестал трактовать пустой результат как «снять регион» и начал восстанавливать сохранённый оригинальный HRGN. На стенде это дало `rgnType=2`, `rgnBox=(0,0)-(48,1440)` вместо полной панели `96x1800`.
- В лог первого Docked-кадра добавляется строка `[DOCKED]` с размерами HWND, BackgroundControl, DPI, кадра и origin. Она позволяет отличить ошибку геометрии от ошибки HRGN без изменения IPC.
- Пороги FITCHECK переведены с физических пикселей на DIP через `fitcheck_tolerance_px()` и `fitcheck_box_within_shape()`. Для Clock `box=[8,1179 57x118]` внутри `ref=[10,871 76x443]` смещение ровно 1 DIP: при 200% допуск равен 2 px, поэтому ложное `viol=1` исчезает. Смещение 3 px по-прежнему нарушает проверку.
- Регрессионные тесты покрывают четыре края при DPI 96/192, устаревший размер фона, переход с частичным HRGN `48x1440` в Docked, возврат в плавающий режим без stale dedup и владельца блика `None` во время смешивания.

## 7. Риски и ограничения

- В TAP сигнал видимого глифа пока приближённый: валидный content-box и видимость элемента; точный сигнал глифа передаёт D через Composition.
- Визуальное применение решений и межпроцессная передача трассы подключены в интеграции с D и B. Точный сигнал видимого глифа и живые замеры остаются `PENDING_LIVE`.
- `-UseRunningDaemon` и сверка `GetConfig` не проверялись на живом демоне в этом раунде, синтаксис и офлайн-часть проверены отдельно.
- Значение `hwndToken` используется только как внутренний ключ и не форматируется в трассу.

## 8. FIX-T2: старт T2_Ext без геометрического перехода

Причина live-блокировки: TAP отправлял первый MotionPlan до завершения caps-согласования daemon с worker. Daemon отвечал `Error`, TAP отключал motion-канал и очищал план. Повторный clean-старт оставался на T1, хотя worker уже принимал LayoutUpdate и рендерил обои.

Исправление:

- `Rejected` от daemon считается временным отказом маршрутизации. TAP повторяет тот же MotionPlan или Prepare с задержкой 50, 100, 200, 400, 800 мс, не более 8 попыток. TransportError по-прежнему отключает канал и оставляет T1.
- Для внешней поверхности без готового Ready создаётся статический MotionPlan длительностью 50 мс. Каждая запись содержит реальный контур из `RoundlyLayoutFrame`, `from == to`, исходные `groupId` и `flags`. План не зависит от готовности глифа и не заменяет несколько островов одним union-прямоугольником.
- Статический план проходит обычный контракт daemon: MotionPlan -> Prepare -> первый успешный Present -> Ready. Внешняя поверхность остаётся скрытой до Ready, смешивание T1/T2 составляет 150 мс.
- При Failed, тайм-ауте 500 мс или исчерпании retries сохраняется T1. Поздний Ready отклоняется по `monitorKey/epoch/generation/transitionId`.
- Диагностика TAP использует префикс `[MOTION]`: caps request/response, Plan send, Prepare send, Ready/Failed recv. Строки не содержат HWND, имён окон и путей.

Регрессии в `test_v13_motion_adapter()` проверяют статические контуры, уникальные токены, сохранение порядка и флагов, валидность короткого плана и backoff retry. Live-проверка остаётся задачей интегратора.

## 9. FIX-T2-2: остановка Prepare/Ready цикла до передачи поверхности

В clean-прогоне `LIVE-v1.3-3` worker отправлял Ready для каждого нового поколения, но TAP оставался на `T1 hasExt=0 useExt=0`: `TransferSurfaceHandle` не доходил до TAP. Причина подтверждается кодом и логом:

- TAP отправлял Prepare после каждого MotionPlan, включая обычные T1-планы. Каждый Ready вызывал новый layout refresh, тот создавал новый transitionId, и цикл повторялся.
- Daemon при каждом LayoutUpdate без анализа заменял `SyncMonitorAnalysis`. Старая очередь удаляла старую запись и добавляла новую в конец. Поток Ready постоянно отодвигал анализ и `PushMonitorAppearance`, поэтому передача поверхности не начиналась.
- В clean-логе нет ни одной строки `Surface transfer recv`, при 9 099 строках `[MOTION]` и 3 037 строках `[STATE]` на T1.

Исправление:

- Prepare отправляется только для плана, которому нужна внешняя поверхность. Обычный T1-план больше не создаёт поверхностный Ready.
- `TapStaticSurfacePlanGate` разрешает один статический план на монитор и раскладку. После Ready повтор запрещён до изменения раскладки или Released. Временный отказ повторяется не чаще 500 мс, не более 8 попыток.
- Пока TAP ждёт pending или уже принятый Ready без bound surface, новые motion-планы не создаются. После `TransferSurfaceHandle` статический план подтверждает первый кадр, затем TAP использует поверхность.
- `TapMotionLogLimiter` ограничивает диагностику 24 строками на монитор за 5 с. Один сбой не может заменить основные логи тысячью строк.
- `DaemonDispatchQueue` coalesce выполняет по месту: новая версия `SyncMonitorAnalysis`, `PushMonitorAppearance` или ForwardLayout сохраняет позицию в FIFO. Повторные layout-сообщения не вытесняют подготовку поверхности.
- Daemon подтверждает повторный Prepare без пересылки worker и не сбрасывает уже принятый Ready. Worker повторно не отправляет Ready после первого успешного Present.

Регрессии покрывают backoff и лимит попыток статического плана, запрет после Ready, смену раскладки, rate limit логов, сохранение позиции coalesce-job в daemon и duplicate Prepare в worker/router. Live-проверка clean-старта и Liquid Frost 35 / Islands остаётся задачей интегратора.

## 10. Интеграционные исправления live v1.3: устойчивый T2_Ext и L5

После DPI-фикса (раздел 11) clean-старт и точечный `apply 0 35 2` включали `T2_Ext`, но полный прогон выявил 76 предупреждений `SurfaceUnavailable` и 361 строку `T2->T1` при смене материала или формы. Причины и исправления:

- `roundlyd.exe` не имел манифеста и не вызывал `SetProcessDpiAwarenessContext`. На 200% DPI `EnumDisplayMonitors` возвращал виртуализированные координаты, ключ монитора не совпадал с TAP/worker, `record_wallpaper_analysis` отклонял анализ, `PrepareRender` и `TransferSurfaceHandle` не выполнялись. Вызов `PER_MONITOR_AWARE_V2` добавлен первым в `wWinMain`; `roundlyd --self-check` проверяет `DPI Awareness` и падает без per-monitor режима.
- TAP сообщает `SurfaceUnavailable` только при отсутствии bound surface или фазе `SourceSwitchPhase::Failed`. Ожидание Ready нового поколения больше не считается потерей поверхности и не запускает повторную передачу handle.
- TAP сохраняет последнюю принятую внешнюю поверхность видимой, пока новое поколение готовится в той же epoch и при той же валидной привязке handle. Смена handle, epoch, `Failed` и `Released` инвалидируют Ready. Первый показ новой привязки ждёт собственный Prepare/Ready.
- UI-поток связывает протокольный переход с `PersistentGlassVisualTree`: `begin_source_switch`, `notify_source_ready`, `notify_source_failed`, `notify_surface_released` и `update(..., nowQpc)`. T1→T2 и T2→T1 смешиваются 150 мс через арифметическую композицию. Во время blend дерево планирует refresh каждые 8 мс, после Preparing - каждые 16 мс до Ready или тайм-аута. Reduced Motion сразу переводит дерево в конечное состояние.
- Старая внешняя поверхность ставится в очередь Released только после последнего использования в дереве. TAP забирает `take_pending_release_transition_id()`, отправляет Released и подтверждает очистку через `notify_surface_released`. Несколько поколений одной привязки сохраняют T2 без T2→T2 мигания; старый transitionId освобождается после Ready нового поколения.
- Worker отвечает `Ack` на `Released` уже вытесненного перехода (idempotent cleanup без изменения активной поверхности), а daemon не пересылает `Released` retired-поверхности в render (`forward=false`). Ранее `Error` от render запускал `note_delivery_failure` и отключал motion-каналы до следующего apply.
- Daemon при `NoCaps` в `onMotionPlan` повторно запрашивает caps у render через `note_peer_ready` и `enqueue_motion_caps_if_needed`, поэтому одиночный сбой доставки не оставляет `T2->T1` до смены конфигурации. Таймауты `ForwardMotionPlan` и `ForwardSurfaceState` подняты с 150 до 500 мс; после любого delivery failure caps сразу переармируются. `route_surface_state` требует render caps только для `Prepare`/`Released`, а `Ready`/`Failed` доставляются в TAP при наличии TAP caps, поэтому временный сброс render caps не проглатывает Ready.
- `TapStaticSurfacePlanGate` при повторном вызове без ready surface переармирует попытки на том же layout signature. Ранее `ready=true` навсегда блокировал новый статический план после тайм-аута source switch, и `T2_Ext` не восстанавливался после Notepad или повторного `apply`.
- `LayoutUpdate` и `SetMonitorAppearance` в worker обновляют состояние, помечают pipeline dirty и отвечают `Ack` без синхронного Present; кадр представляет основной цикл. Это убирает блокировку dispatch-очереди daemon (замерено 63-250 мс) и ускоряет доставку Ready.
- `RgnCalculator::compute_window_rgn` сохраняет зазор между островами не меньше `max(minClickPx, 3 DIP, 6 px)`. На 200% DPI физические зазоры HRGN для Islands равны `6/6 px`, что проходит live-soak L5 (`>= 6 px`). Проверять L5 нужно DPI-aware процессом: DPI-unaware PowerShell видит виртуализированные координаты 48x900 и зазоры 2-3 px.

Проверка: `build_all -Arch x64 -RunTests` exit 0 (`contracts 21726/0`, render PASS, `tap 5559/0`, `daemon 2339/0`, `settings 7247/0`, `dock polish 8363/0`); `perf_gate` 9/9 PASS (`avg=0.3548ms`, `p95=0.3644ms`). Live: clean-старт `T2_Ext`, 4 смены формы (`Islands -> Capsule -> Circles -> Islands`) дали `T2_Ext=19`, `T2->T1=4` (переходные 2-75 мс), `SurfaceUnavailable=0`, `[ERR]=0`, `[FITCHECK] viol=0`; Docked `rgnType=0` при окне `96x1800`; в покое 4 с нет строк `[STATE]`/`[MOTION]`.

## 11. FIX-R13-02-03B: восстановление T2 и очередь Released

- После фактического ухода дерева с External протокольный `TapSourceSwitchState` переводится в Idle. Повторный T2 на том же layout signature больше не блокируется фазой Settled и может отправить новый статический план.
- Failed для уже активного внешнего transitionId помечается даже из Settled. Ready очищается, поздний Ready отклоняется, статический план снова разрешён.
- `accept_external_generation` запрещён во время активного свитча. Если Ready нового поколения пришёл в окне T2→T1 blend, TAP перезапускает свитч к External вместо замороженного состояния 50/50.
- Повторная синхронизация того же Ready не перезапускает уже идущий External свитч: Preparing получает `notify_source_ready`, Ready/Blending остаются без изменений.
- Очередь `SurfaceState` хранит записи по `transitionId`. Несколько Released одного монитора не перезаписывают друг друга в pending и retry.
- Ready принимается во временную переменную и попадает в карту только после успешной проверки привязки.
- В текущем IPC нет отдельного события render DeviceLost для TAP. Поэтому TAP полагается на Failed/Released от daemon; прямой вызов `notify_device_lost` остаётся в API дерева и покрыт офлайн-тестом.

## 12. FIX-R13-06B/06C/06D: атомарный compact commit и bounded fallback

- `TapLayoutCommitGate` принимает новый `layoutFrame` только после двух одинаковых валидных refresh. `hasUnarrangedElement`, `!animFirstFrameOk`, `needStabilizationCheck`, невалидные protected boxes и дрожание кадра сбрасывают согласование.
- Бюджет невалидных кадров и бюджет дрожания candidate разделены. Первый валидный candidate не расходует бюджет отказа. После 8 последовательных отказов TAP прекращает планировать refresh, сохраняет candidate и записывает последний валидный кадр из `m_lastValidLayoutByMonitor` в `[LAYOUT]` вместе с `rejects`, `stop` и `fallback`. Fallback обновляет внутреннее committed-состояние gate.
- Следующее валидное внешнее наблюдение после `stopRefresh` открывает новое ограниченное окно. Сохранённый candidate может завершить согласование, а новый target принимается после двух валидных кадров. Если валидного кадра ещё не было, refresh также останавливается без commit, но следующее внешнее событие не блокируется навсегда.
- Compact Dock сначала рассчитывает целевые координаты без записи `RenderTransform`. Production передаёт `deferTransforms=true`; native transforms применяются только в refresh, где gate принял соответствующий `layoutFrame`. Отказ записи откатывает новый batch к последнему закоммиченному compact-состоянию. Если commit ещё не было, восстанавливаются исходные значения. `ResetTaskbar` и Safe Mode по-прежнему откатывают всё к исходным значениям.
- `apply_pending_transforms()` возвращает текущее compact-состояние даже без pending batch: `alreadyApplied` сохраняет `active` и применённые offsets, а `Disabled` сохраняет причину отключения. При отказе transform batch в `cdRes` попадают восстановленные `applied*OffsetPx`, `transformCommitFailed`, `inFallback` и `fallbackReason=InvalidGeometry`. `[LAYOUT]` выводит эти failure-поля вместе с причиной отказа gate. Hysteresis solver в deferred-режиме продвигается по валидным agreeing-кадрам даже тогда, когда gate удерживает native transforms.
- Бюджет unarranged-повторов и бюджет solver-стабилизации разделены. На переходе `hasUnarrangedElement: true -> false` контроллер сбрасывает `stabilizationRefreshRetries`, поэтому первый кадр `needStabilizationCheck` планирует один refresh даже после восьми unarranged-отказов. Gate остаётся остановленным до валидного наблюдения; два следующих валидных кадра завершают commit без дополнительного внешнего события.
- Worker вызывает `MotionSampler::submit(..., preferCommittedFrom=true)`. Static geometry barrier действует только для плана, где все записи являются zero-delta Move/Dissolve. Такой план не подменяет `effectiveFrom` prior-силуэтом даже у legacy caller с `preferCommittedFrom=false`. Смешанный план сохраняет `plan_same_target`: повтор с новым `transitionId` не перезапускает движущиеся записи.
- Для связанной внешней поверхности T2/T3 записи плана получают `from = to`: worker сразу рисует целевой силуэт, presence остаётся на `MotionAction`. T1 fallback без bound surface сохраняет локальный морфинг форм.
- `Remove -> Appear` при `preferCommittedFrom=true` восстанавливает масштаб по carried `fromPresence`, а не по декоративному `from=0,94`. При presence 0,5 масштаб остаётся 0,98, при carried presence 0 становится 0,96 и совпадает с концом Remove. Свежий Appear без prior сохраняет декоративный старт 0,94.
- First-frame/FITCHECK проверяет content/chrome protected boxes по фактическим записям `build_tap_layout_motion_records()` на сэмплах 0/25/50/75/100%. Любой tokenless shape блокирует commit внешнего плана и попадает в лог как `token0=1`.
- Диагностика `[LAYOUT]` и `[MOTION] Plan send` под существующим лимитером содержит frame rects, причину отказа, число отказов, fallback, HRGN rects и from/to по токенам.

Офлайн-регрессии покрывают burst `438 -> 601 -> 655 -> 709 -> 438`, новый target после burst без досрочной записи transforms, 44 px recenter `F -> C`, protected boxes Start/T3/Telegram/Chrome/Notepad/шеврона на `t=0..160 мс`, tokenless island, два плана через 3 мс, worker default с prior и Remove→Appear с `true`. FIX-R13-06C добавляет production-сценарий `6 unarranged + 1 solver + 2 valid`, fallback с prior commit и без него, сохранение candidate после stop, отказ transform batch на середине с восстановлением последнего commit, смешанный same-target план и полностью статический TAP barrier. FIX-R13-06D добавляет сценарий `8 unarranged + 1 solver + 2 valid` с независимым refresh контроллера, проверку `7 + 2`, сохранение compact-состояния при `alreadyApplied`/`Disabled` и восстановленные offsets после transform failure. Проверка `roundly_tap_tests`: `6458 checks, 0 failed`. Live/DWM остаётся `PENDING_LIVE`.

## 13. FIX-R13-07A: уходящий контур T1 и возврат с новым токеном

- `tap_t1_visual_shapes_with_removals()` добавляет к текущему `TapLayoutSnapshot` только активные записи `Remove` с `presence > 0` и `progress < 1`. Контур удалённой фигуры остаётся в `clipRects` и `localShapeStates` до собственного endpoint 90 мс, затем исчезает из визуального списка.
- Локальные hit-targets по-прежнему строятся только из текущего layout. `MotionHitShape` исключает `Remove`, а HRGN вычисляется из принятого `layoutFrame` без удалённого контура.
- `MotionSampler` при новом токене и нескольких фигурах одной роли ищет prior только среди активных `Remove`. Presence переносится лишь при единственном подходящем перекрытии не ниже 0,20 и отсутствии near-tie по центру; живой сосед не может стать донором состояния.
- Регрессия проходит реальные снимки `A+B -> A -> A+B` через `make_tap_layout_snapshot`, `build_tap_layout_motion_records`, `TapMotionPlanState` и `MotionSampler(preferCommittedFrom=true)`. На 45 мс проверены `B Remove p=0,5/scale=0,98`, `A p=1/scale=1`, отсутствие B в hit-test и HRGN, возврат с токеном 102 и 103 без скачка к 0,94 и очистка на 90 мс.
- `composition_motion_cases.h` дополнительно проверяет, что после endpoint удаляются clip, body/rim/inner-shadow shapes и запись локального состояния B.

## 14. FIX-R13-07B: изоляция Prepare и безопасный Detach

- Новый MotionPlan вытесняет только Prepare того же `monitorKey`. Pending и retry Prepare другого монитора сохраняются, как и все Released. Регрессия проверяет два монитора, вытеснение старого Prepare своего монитора и сохранность обоих Released.
- Detach и reset сначала снимают использование поверхностей всеми деревьями: активный внешний источник переводится в Failed, pending release IDs извлекаются до `reset()`, затем дерево очищается. Released ставится в очередь только после удаления последней ссылки на поверхность.
- Штатный Detach с живым daemon включает режим `surfaceDrainMode`: отправитель пропускает прочие сообщения и отправляет только Released. UI-поток ждёт не более 750 мс, после чего teardown очищает очередь и Detach останавливает потоки. При `m_daemonPid == 0`, завершённом процессе daemon или недоступном endpoint ожидание не блокирует автономный rollback.
- Reset не останавливает отправитель и использует тот же порядок «дерево -> Released», поэтому сообщения остаются в обычной outbound-очереди.
- Проверка `roundly_tap_tests`: `6495 checks, 0 failed`. Добавлены bounded-drain policy, два Released при задержанном sender, Detach с доступным mock daemon и Detach без daemon endpoint. Live/DWM не запускались.

## 15. FIX-R13-07C: сохранение Remove и протокольные отказы

- TAP включает `retainActiveRemovals` в `MotionSampler`. Активные `Remove` хранятся отдельно от текущего плана вместе с исходными `startQpc`, `delayMs`, `durationMs` и частотой QPC. Новый план, включая `A -> A` после смены поколения дерева, не заменяет этот набор.
- При выборке сохранённый Remove дополняет текущий план до исходного endpoint 90 мс. На 45 мс B остаётся `p=0,5/scale=0,98`, на 89 мс присутствует, на 90 мс удаляется из визуального списка. `active()` и `next_deadline_qpc()` учитывают сохранённый срок.
- Возврат B с прежним или новым токеном использует сохранённое состояние один раз. После принятия Appear запись Remove не дублируется и срок не продлевается; выбранный донор исключается из кандидатов и из сохранённого набора даже при небольшом сдвиге геометрии (1-2 px), а точное совпадение токена резервирует донора до геометрического поиска, поэтому один Remove не может передать состояние двум Appear. Текущий layout по-прежнему единственный источник hit-targets и HRGN.
- `MotionPointer Rejected`, исчерпанные повторы `MotionPlan` и `Prepare` не выключают motion-канал и не очищают очередь Released. Неотправленные Released из уже извлечённого локального пакета возвращаются в очередь.
- При `TransportError` канал отключается, но ожидание не становится бесконечным. Detach сразу получает сигнал завершения drain; reset сохраняет Released в очереди для следующего соединения.
- Регрессии с настоящим `outbound_client_main` и локальным mock daemon проверяют Ack/Error на Up при Detach и reset, оба Released, исчерпание повторов Prepare, отказ локального плана, недоступный endpoint и штатную отправку. `roundly_tap_tests`: `6622 checks, 0 failed`, три повторных прогона дали тот же счёт. Live/DWM не запускались.
