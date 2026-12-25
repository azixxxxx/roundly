# Roundly v1.3. T1 Composition: паритет слоёв, ввод и передача источника

Ветка `v1.3/liquid-glass`, база `3da1c6d`. Роль D3, пара S3. Документ фиксирует интерфейс слоёв T1, поведение `PersistentGlassVisualTree` и проверки, которые выполняет `tests/tap_tests/composition_motion_cases.h`.

## 1. Результат

`src/tap/composition_tree.{h,cpp}` переводит T1 на готовую передачу источника T1↔T2, локальные градиенты по контуру, внутреннюю тень, один радиальный блик и локальное состояние фигур. TAP теперь вызывает `begin_source_switch`/`notify_source_ready`/`notify_source_failed`/`notify_surface_released` в UI-потоке и передаёт `nowQpc` из `tap_qpc_now()`. Внешняя поверхность T2 не показывается до первого `Ready` с совпадающими `monitorKey`, `epoch`, `generation`, `transitionId` и серийным номером привязки handle. Последняя принятая поверхность остаётся видимой, пока следующее поколение готовится в той же epoch и при той же валидной привязке. После `Ready` идёт линейное смешивание premultiplied RGBA 150 мс, общий геометрический клип на время T1 и blend ставится один раз на группу. Settled T2/T3 не получает второй clip: силуэт задаёт шейдер внешней поверхности. `Failed`, тайм-аут 500 мс, потеря устройства и `Released` видимой поверхности оставляют доступный T1, поздний `Ready` отклоняется. Старый вызов `update` с `useExternalSurface` без `begin_source_switch` сохранён только для совместимости прежних тестов; рабочий TAP использует Ready-gated путь, а `externalSurfacePending` позволяет связать кисть до Ready без показа поверхности.

Проверка на рабочей машине: общий `roundly_tap_tests` прошёл со счётом `6495 checks, 0 failed`, включая `composition_motion_cases.h`. В этом исправлении собраны `RoundlyTAP` и `roundly_tap_tests`. Полный `build_all -RunTests` не запускался. Live-проверки остаются за интегратором.

## 2. Слои T1 и отсутствие швов

Дерево сохраняет один экземпляр визуалов на хост (`creation_count() == 1`). Внутри `m_glass` лежит единственный `m_content`, клип `CompositionGeometricClip` висит на `m_glass` для T1 и Ready-gated blend и строится из объединения `clipRects` один раз. В Settled external-only клип снимается: внешняя поверхность уже содержит требуемый силуэт. Внутри `m_content` ровно семь слоёв в фиксированном порядке: внешняя поверхность T2, общий `backdrop` (`CompositionEffectBrush`: GaussianBlur, LinearTransfer, Composite SOURCE_OVER с tint), tint-подложка, шум, тело Liquid, внутренняя тень, блик.

- Один общий `backdrop` на группу: эффект-кисть одна, независимых Acrylic-плиток на фигуру нет. `HostBackdropBrush` не попадает в `MaskBrush.Source`: маска тени сделана через `CompositionVisualSurface`.
- Градиенты по контуру локальные: для круга, вытянутой капсулы и прямоугольника сохраняются прежние ветви тела, торцевых радиальных пятен и кромок. Направление света `L` нормализуется из `lightDirX/Y`, при нулевом входе берётся штатное `(-0,52, -0,85)`. Направление дуги и градиента внутренней тени меняется вместе с `L`.
- Внутренняя тень `m_innerShadowVisual`: отдельный `ShapeVisual`, по одной фигуре на контур (`inner_shadow_shape_count() == clipRects.size()`), штрих по вложенному контуру с градиентом от прозрачного края на светлой стороне к тёмному на теневой. Глубина 4..8% по Frost: `0,04 + 0,04 · f`, где `f = clamp((blurDips - 1,2)/8,8, 0, 1)`. Светлая тема ослабляет на 15%. Счётчики `body_shape_count()` и `rim_shape_count()` не изменились: прежние тесты сохраняют ожидания 2/3 для круга и 3/5 для капсулы.
- Один локальный радиальный блик: `m_highlightSprite` с `CompositionRadialGradientBrush` и `ExpressionAnimation` по позиции указателя. Второго динамического радиального спрайта нет.
- Единицы: `clipRects` и градиенты в DIP; при `dpiScale = 1,5` контурная линия 1 физический px имеет толщину `1 / 1,5` DIP (`last_rim_stroke_dips()`), координаты клипа и градиентов в DIP не меняются.
- Конфликт `clip fade` и `motionOpacity` исключён: при включённых `useLocalShapeStates` глобальный `motionScale/Offset/Opacity` не применяется к панели, `m_content.Opacity` принудительно равен 1, переход прозрачности клипа не запускается.

## 3. Локальные состояния фигур и Presence

`VisualUpdateParams` получил необязательные поля `useLocalShapeStates`, `localShapeStates` (параллельно `clipRects`) и `nowQpc`. Элемент `T1LocalShapeState` содержит `presence`, `scale`, `hover`, `press`, `hasGlyph`. TAP теперь заполняет эти поля через `motion_sample_to_t1_local_states()` и `apply_motion_sample_to_t1_local_states()`; общий доминирующий преобразователь используется только как fallback при неполной идентичности контуров.

- Масштаб применяется к каждой фигуре локально вокруг её центра (`t1_local_shape_rect`), клип пересобирается по фактическим контурам. Доминирующая запись плана больше не масштабирует всю панель.
- Состояния собираются в порядке `clipRects`. Токен даёт точное совпадение, уникальная роль или перекрытие геометрии покрывают синтетические токены статического плана. Запись соседней фигуры не получает чужие `presence` или `scale`.
- `MotionLocalPointerState` хранит фазы указателя и цели `MotionLocalTarget`. Hover и press применяются только к токену цели; Move не переносит физическое удержание на соседа. TAP обновляет локальное состояние независимо от доступности motion-канала daemon.
- `presence` умножает прозрачность градиентов тела, кромок и внутренней тени через `t1_presence_coverage(p, hasGlyph)`: при наличии глифа покрытие сразу 1, без глифа используется `S(0, 0,15, p)`.
- `hover` усиливает тело до 5% и кромки до 25%, `press` снижает яркость слоёв на 20%. Когда локальные состояния активны, общий `m_hoverWeight/m_pressWeight` не добавляет второй множитель к телу и кромкам; он остаётся только для радиального блика.
- Разворот `Remove -> Appear` переносит текущую геометрию: `t1_presence_scale(true, t, currentScale)` идёт от `currentScale` к 1 и не применяет 0,94 повторно. При удалении 1→0,96. При развороте `currentScale` восстанавливается по сохранённому `fromPresence`: presence 0,5 даёт 0,98, carried presence 0 даёт 0,96 без скачка к 0,94. Свежий Appear без prior сохраняет декоративный старт 0,94→1. Это работает и для TAP-пути `preferCommittedFrom=true`, где запись Appear содержит декоративный `from=0,94`.
- Обработанный дочерний клик на другом DPI: TAP передаёт позицию в DIP (`tap_pointer_to_background_dip`), дерево работает в DIP, поэтому размер блика (2×minDim) и центр градиентов не зависят от масштаба. Ошибочная координата приводит к `reset_interaction`, остатка в (0,0) нет: смещение и прозрачность блика обнуляются.

## 4. Hover, press и события отмены

Числа согласованы с §5.2 ТЗ и `roundly_motion.h`:

| Событие | Цель | Длительность и кривая | Где видно |
|---|---|---|---|
| Hover вход | масштаб блика 1,06, амплитуда ×1,20, тело +5% | пружина ζ=0,86, период 200 мс | `apply_highlight_scale(..., spring=true)`, `hover_weight()` |
| Hover выход | масштаб 1,0, прозрачность 0 | 140 мс, E | `last_highlight_duration_ms() == 140`, `spring=false` |
| Press вниз | масштаб 0,96, яркость ×0,80, радиус локального свечения 26 DIP, вклад свечения до 0,06 | 70 мс, E | `highlight_scale()`, `highlight_glow_radius_dips()`, `highlight_opacity_target()` |
| Press отпуск | масштаб к текущему hover (1,06), радиус к обычному | 130 мс, E | `last_highlight_duration_ms() == 130`, `spring=false` |
| Отмена (Cancel, CaptureLost, Leave, удаление, запрет) | немедленный сброс | без анимации | `reset_interaction`: прозрачность 0, масштаб 1, Offset 0, `IsVisible(false)` |

Формулы вынесены в чистые helper-функции `t1_interaction_highlight_opacity` и `t1_hover_body_gain`. Суммарная прозрачность блика ограничена `kT1HoverMaxOpacity = 0,08`; при press яркость отражения падает до 0,8, локальное свечение занимает свободный запас до 0,06. `set_hover_active` не включает WUC-блик, когда активна внешняя поверхность или идёт передача источника.

## 5. Передача источника T1↔T2

Интерфейс `PersistentGlassVisualTree`:

```cpp
bool begin_source_switch(monitorKey, epoch, generation, transitionId, nowQpc,
                         T1SourceKind target, blendDurationMs = 150);
bool notify_source_ready(epoch, generation, transitionId, nowQpc, firstFrameValid = true);
bool notify_source_failed(transitionId);
bool notify_device_lost(transitionId = 0);
void notify_surface_released(transitionId);
uint64_t pending_release_transition_id() const;
uint64_t take_pending_release_transition_id();
```

Последовательность для TAP (S3):

1. При старте перехода вызвать `begin_source_switch(..., target=External)` или `target=InProcess`. Для T2→T1 локальный T1 уже готов, поэтому TAP сразу вызывает `notify_source_ready`; для T1→T2 ждёт Ready worker. Текущий источник остаётся видимым, исходящий динамический блик гасится (`glint_owner() == None`).
2. Передавать поверхность в `VisualUpdateParams` как раньше и обязательно передавать метку времени `nowQpc` (поле `vp.nowQpc` или перегрузка `update(vp, nowQpc)`). До Ready TAP использует `externalSurfacePending=true`, чтобы дерево связало кисть, но не показало её.
3. На `SurfaceState Ready` с совпадающими идентификаторами и серийным номером привязки вызвать `notify_source_ready`. Чужие, повторные, поздние Ready без Prepare и Ready после смены handle возвращают `false`, увеличивают `rejected_ready_count()` и не меняют фазу.
4. На `Failed` вызвать `notify_source_failed`. Тайм-аут 500 мс от `begin` проверяется также внутри `notify_source_ready` и `update`. Все пересчёты используют `tap_qpc_frequency()`, а не 10 МГц по умолчанию.
5. После завершения смешивания для снятой внешней поверхности забрать `take_pending_release_transition_id()` и отправить `SurfaceState Released`; затем вызвать `notify_surface_released(id)`. До этого момента кисть и поверхность остаются связаны с деревом.
6. Несколько поколений одной привязки принимаются через `accept_external_generation`: T2 не мигает, старый transitionId отправляется в Released только после Ready нового поколения. `Released` видимой поверхности запрещает повторное использование Ready.

Правила смешивания:

- До `Ready` новая внешняя поверхность скрыта (`external_visual().IsVisible() == false`), старый T1 видим.
- На `Ready` в течение 150 мс веса линейны: `oldWeight = 1 - t`, `newWeight = t`, сумма постоянна. Смешивание идёт через `CompositionEffectBrush` с `D2DArithmeticCompositeEffect` (коэффициенты `C1=0, C2=newWeight, C3=oldWeight, C4=0`, `ClampOutput=true`), источники `New` и `Old` заданы кистями. Общий геометрический клип на `m_glass` при этом не пересобирается.
- Слои T1 (тело, кромки, тень, внутренняя тень) получают вес `oldWeight` при уходе на T2 и `newWeight` при возврате на T1. Динамический блик в фазе смешивания выключен; после расселения один владелец: T1 - `Wuc`, внешняя поверхность - `Shader`.
- Независимые `Opacity 1-t` и `t` через source-over дают провал альфы: при `t=0,5` и непрозрачных источниках альфа равна 0,75. Helper `t1_source_over_independent_alpha` фиксирует это как запрещённый вариант, `t1_blend_premultiplied` даёт 1,0.
- Если фабрика арифметической композиции недоступна, после `Ready` выполняется атомарная замена с причиной `EffectGraphUnavailable` (`source_blend_mode() == AtomicFallback`). На проверенной машине фабрика создаётся, режим `ArithmeticComposite`.
- `Failed`, тайм-аут и `notify_device_lost` оставляют T1; при потере устройства активная внешняя поверхность снимается и ставится в очередь на `Released`. Для устоявшейся External фаза явно переводится в `Failed`, поэтому повторный `useExternalSurface=true` без нового Ready не может снова показать слой. `notify_surface_released` не скрывает активную поверхность: закрытие плана не уничтожает её идентичность.
- Быстрый `A -> B -> C` для внешних поверхностей: незавершённый переход откатывается к прежней видимой поверхности A, поверхность B ставится в очередь освобождения, после `Ready` C идёт обычное смешивание A→C, затем в очередь попадает A.
- `accept_external_generation` принимается только при отсутствии активного свитча. Ready нового поколения в окне T2→T1 blend вызывает перезапуск свитча к External; замороженного blend 50/50 не остаётся. Повторный sync того же Ready не перезапускает уже идущий External свитч.
- T1-источник blend берётся из фактически заполненного `m_backdropSprite`: Liquid/Acrylic используют acrylic-кисть, WindowsBlur - blur, Mica - mica. Solid/Clear/tint-only не имеют effect-кисти и переходят в `AtomicFallback` с причиной `EffectGraphUnavailable`.
- Шум Acrylic остаётся видимым во время blend и получает вес T1-слоя. После Settled он не накладывается на внешнюю поверхность.

## 6. Политики и доступность

- `kAppearanceDisabled` скрывает все слои и внешнюю поверхность, сбрасывает ввод.
- `kAppearanceHighContrast` и `kAppearanceTransparencyOff` отменяют активную передачу с причиной `PolicyRestricted`, показывают непрозрачный tint T0, гасят внешнюю поверхность и блик.
- `kAppearanceSaver` переводит Liquid на лёгкий путь: отменяет внешнюю передачу, скрывает тело и внутреннюю тень, обнуляет hover/press и владельца блика.
- Reduced Motion (`animationsEnabled=false`) и системные анимации off немедленно сбрасывают ввод, не запускают клип-переход и переводят активный T1↔T2 свитч в точное конечное состояние. Локальные `presence/scale/hover/press` при этом обнуляются до статичного конца: `presence=1`, `scale=1`, `hover=0`, `press=0`. Статический материал и нативные глифы не затрагиваются.

## 7. Проверки и воспроизведение

`tests/tap_tests/composition_motion_cases.h` подключается в `tests/tap_tests/tap_tests.cpp` через существующий `__has_include` хук и вызывает `run_composition_motion_cases()`. Содержимое:

- чистые формулы: линейное premultiplied смешивание, провал независимого source-over, hover/press/glow, presence coverage и разворот масштаба Remove→Appear, локальный масштаб контура;
- T1: один общий backdrop, 7 слоёв, 1 геометрический клип, внутренняя тень, направление градиентов и дуг при смене L, зависимость от Frost, DPI 150%, локальные состояния без глобального масштаба панели, отсутствие конфликта clip fade и motionOpacity;
- R13-05: helper собирает состояния в порядке `clipRects`, проверяет Appear/Remove/разворот 0,98→0,99, presence 0/50/100%, stagger, hover/press по токену, fallback по уникальной роли и нейтральные глобальные поля `vp`; дерево меняет только затронутый контур и его градиенты, не двигает соседа, не удваивает hover/press и обнуляет локальные импульсы при Reduced Motion, High Contrast и Battery Saver;
- ввод: hover-пружина 200 мс, press 70 мс, отпуск 130 мс, выход 140 мс, радиус свечения 26 DIP, отмена без остатка, подавление при Reduced Motion, клик на другом DPI;
- передача: скрытая T2 до Ready, `externalSurfacePending` без показа, отказ чужого Ready, 0/25/50/75/100% линейное смешивание без провала альфы, один владелец блика, поздний Ready, Failed, тайм-аут 500 мс, потеря устройства, Released видимой поверхности, быстрый A→B→C, одинаковые поколения одной привязки, Reduced Motion, политика High Contrast и Battery Saver;
- FIX-R13-02-03B: T2→T1→T2 без смены layout signature, Failed активной T2 из Settled, Ready нового поколения во время T2→T1 blend, выбор blur/mica/acrylic-кисти, AtomicFallback для Solid/Clear, сохранение шума Acrylic и два Released одного монитора;
- восстановление исходного дерева: неизменные ABI визуалов, `creation_count() == 1`, базовые значения после всех сценариев, чистый `reset()`.

Изолированный D3 harness (вне репозитория, `cl /W4 /WX`) компилирует `src/tap/composition_tree.cpp`, `src/tap/squircle_geometry.cpp` и `tests/tap_tests/composition_motion_cases.h`. В этом исправлении он повторно не запускался; актуальная проверка выполнена общим `roundly_tap_tests`: `6495 checks, 0 failed`.

Общие команды приёмки `build_all.ps1`, `perf_gate.ps1` и live-сценарии выполняет интегратор.

## 8. Границы и риски

- T1 по-прежнему не выполняет преломление и RGB-разделение: это векторная аппроксимация света, глубины, тени и блика. T2 остаётся основным оптическим путём.
- Визуальное качество смешивания через `CompositionEffectBrush` проверено на уровне создания фабрики, кисти, коэффициентов и весов; попиксельный readback кадра T1 на GPU в изолированном тесте не снимался. Это live-проверка интегратора.
- Локальная `presence` в T1 умножает градиенты слоёв и масштабирует контур; общий backdrop под фигурой не получает отдельную альфу на фигуру, так как это один общий слой с одним клипом. Для глифов покрытие остаётся полным.
- При недоступной фабрике арифметической композиции включается атомарная замена с записью причины; на целевом стенде это считается fallback, а не плавным переходом.
- `tap_site.cpp` использует Ready-gated путь дерева, scoped Ready по привязке handle, отложенный Released и локальные `MotionLocalPointerState`/`MotionLocalTarget` для T1. Визуальное качество смешивания на DWM и реальные кадры T1/T2 остаются `PENDING_LIVE`; офлайн-тесты проверяют фазы, веса, клип, владельца блика, локальные состояния и порядок освобождения.
- `sample_tap_handoff` использует общую частоту QPC и возвращает `HighlightSource::None` в Preparing/Blending. Единственный динамический владелец включается после Settled: WUC для T1 или Shader для внешней поверхности.

## 9. FIX-R13-06B: внешний силуэт, атомарный layout и локальные кромки

- В Settled external-only `m_glass.Clip()` равен `nullptr`. Внешний sprite остаётся внутри `m_content`, но целевой `clipRects` больше не режет поверхность worker'а. Силуэт и оптика задаются шейдером.
- T1 и Ready-gated blend сохраняют геометрический клип. При возврате T2 -> T1 клип восстанавливается из актуальных `clipRects`.
- T2/T3 MotionPlan получает `from = to = current`: геометрия не морфится, а `MotionAction` продолжает управлять presence. Worker передаёт `preferCommittedFrom=true`; zero-delta Move/Dissolve остаётся статическим barrier только у полностью статичного плана даже с prior по токену или роли. Смешанный план сохраняет исходные часы движущихся записей при повторной отправке того же target.
- Compact Dock не пишет native `RenderTransform` до принятия соответствующего `layoutFrame`. После 8 отказов gate прекращает собственный refresh и оставляет последний валидный кадр, но сохраняет candidate и открывает новое ограниченное окно на следующем валидном внешнем событии. Бюджет unarranged-повторов не расходует бюджет solver-стабилизации: первый arranged-кадр после burst получает отдельный refresh контроллера. Отказ transform batch возвращает последний закоммиченный compact-frame, а не исходные значения. Tokenless shape блокирует внешний commit, coverage считается по фактическому плану.
- FIX-R13-06C: fallback обновляет внутреннее committed-состояние gate; production-сценарий `6 unarranged + 1 solver + 2 valid` доходит до commit. Failure-injection проверяет восстановление четырёх transform-значений после отказа на втором AppButton и обычный rollback `ResetTaskbar`/Safe Mode. Carried presence 0 даёт масштаб 0,96, свежий Appear остаётся 0,94.
- FIX-R13-06D: сценарий `8 unarranged + 1 solver + 2 valid` доходит до commit без дополнительного внешнего события. `apply_pending_transforms()` без pending batch сохраняет `active`/`Disabled` и применённые offsets; после transform failure диагностика получает восстановленные offsets и `fallbackReason=InvalidGeometry`.
- Docked T1 передаёт локальный `cap_mul_for(0)` в единственную кромку. Presence, hover и press работают без геометрического clip.
- Регрессии в `composition_motion_cases.h` проверяют отсутствие clip после Settled, сохранность clip при смене целевых прямоугольников на внешней поверхности, восстановление clip после возврата на T1, Docked-кромку и Failed после DeviceLost на устоявшейся External.
- Офлайн-проверка не заменяет покадровый DWM-захват на разблокированном стенде.

## 10. FIX-R13-07A: визуальный контур Remove без hit-test

- T1 строит визуальный список как текущий layout плюс активные `Remove`. Для каждого добавленного контура создаются `SquircleRect` и `T1LocalShapeState`; presence и scale идут по кривой Remove до 90 мс. На endpoint запись не добавляется, а дерево пересобирает клип и слои без неё.
- Текущий layout остаётся единственным источником `slot.localTargets` и HRGN. Удалённый контур не участвует в `motion_hit_shape_is_target`, локальном hit-test и `RgnCalculator`.
- При возврате с новым токеном sampler переносит presence только от единственного подходящего `Remove` той же роли. Проверяются перекрытие не ниже 0,20 и отсутствие near-tie по центру. Сосед с действием `Move` не рассматривается как донор.
- Дерево проверено на двух контурах: mid Remove сохраняет второй clip и состояние, а completed Remove уменьшает `last_clip_rect_count`, `body_shape_count`, `rim_shape_count`, `inner_shadow_shape_count` и `last_local_shape_states` до одной фигуры.
- Полная последовательность `A+B -> A -> A+B` с токенами 102 и 103 проверена в `test_v13_motion_adapter()`: 45 мс дают B `p=0,5/scale=0,98`, A остаётся `p=1/scale=1`, hit-test и HRGN не содержат B, возврат не начинает с 0,94, на 90 мс контур очищен.

## 11. FIX-R13-07B: Released после последнего использования

- `cleanup_all_persistent_trees()` и одиночное удаление дерева сначала вызывают `notify_source_failed()` для активного внешнего transitionId, извлекают pending release IDs и только затем выполняют `reset()`. Released ставится в очередь после очистки всех деревьев.
- `release_all_motion_and_clear()` дополнительно отправляет Released для всех оставшихся записей `m_surfaceStateByTransitionId`. Reset сохраняет отправитель и использует этот порядок без drain-паузы.
- Detach с живым daemon ограничивает отправку 750 мс. В режиме drain удаляются Prepare и непрофильные сообщения, но сохраняются Released; повторный Released считается безопасным. При недоступном daemon режим не включается, поэтому rollback не ждёт чужой процесс.
- Очередь Prepare теперь вытесняется по паре `monitorKey + transitionId`: план монитора 2002 не удаляет повтор Prepare монитора 1001. Оба Released сохраняются в pending и retry.
- Регрессии покрывают pending/retry двух мониторов, вытеснение старого Prepare своего монитора, оба Released, задержанный sender и Detach без daemon endpoint. Общий счёт: `6495 checks, 0 failed`.

## 12. FIX-R13-07C: повторный план и сохранение Released

- Сохранённые Remove-контуры T1 живут отдельно от текущего sampler-плана. Промежуточный принятый `A -> A` не удаляет B и не перезапускает его 90 мс. На 45 мс сохраняется `p=0,5/scale=0,98`, на 89 мс контур ещё есть, на 90 мс дерево получает только A.
- Возврат B до endpoint расходует сохранённое состояние один раз, в том числе с новым токеном. Сосед A остаётся `p=1/scale=1`. HRGN и hit-test не расширяются сохранённым контуром. После принятого переноса донор удаляется из sample и списка T1 независимо от сдвига, а конкурирующий Appear получает свежий старт 0,94.
- Протокольный отказ другого motion-сообщения не выключает канал и не очищает Released. Локальный пакет отправителя восстанавливает неотправленные Released через `restore_released()`.
- Тесты с реальным отправителем и mock daemon покрывают Detach/reset с Ack и Error на Up, оба Released, последнюю попытку Prepare, отказ MotionPlan, недоступный endpoint и нормальное завершение. `roundly_tap_tests`: `6622 checks, 0 failed`, три повторных прогона. Офлайн-проверка не заменяет live/DWM-приёмку.
