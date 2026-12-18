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

## 6. Риски и ограничения

- В TAP сигнал видимого глифа пока приближённый: валидный content-box и видимость элемента; точный сигнал глифа передаёт D через Composition.
- Визуальное применение решений и межпроцессная передача трассы подключены в интеграции с D и B. Точный сигнал видимого глифа и живые замеры остаются `PENDING_LIVE`.
- `-UseRunningDaemon` и сверка `GetConfig` не проверялись на живом демоне в этом раунде, синтаксис и офлайн-часть проверены отдельно.
- Значение `hwndToken` используется только как внутренний ключ и не форматируется в трассу.
