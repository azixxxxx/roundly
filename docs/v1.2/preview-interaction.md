# Preview interaction и GPU-данные v1.3

## Контракт

`GlassShapeGpu` остаётся 64 Б. Поле `packedFlags` имеет тип `uint32_t` и offset 28. Младший байт хранит `wire.flags & 0xFF`, байты 8..15, 16..23 и 24..31 хранят округлённые `(1-presence)`, `hoverWeight` и `pressWeight`. Старые нули добавочных байтов означают `presence=1` и нулевые локальные веса.

`SetShapes(shapes, count, visualStates)` принимает параллельный массив `ShapeVisualState { presence, hover, press }`. Индексы состояний относятся к исходному массиву до сортировки. Группы сортируются `std::stable_sort` по `groupId`, поэтому порядок фигур внутри группы и соответствие состояний сохраняются. `UpdateShapeVisualStates` меняет только веса и `packedFlags`, без перестройки layout.

`SetPointerPosition` отмечает позицию как более новую, чем `cursorX/cursorY` из последующего `RoundlyLayoutFrame`. `SetLayoutFrame` не перезаписывает такую позицию. Недействительная позиция передаётся в шейдер как `-10000`, поэтому остаточного блика в `(0,0)` нет.

## Preview

Новые экспорты совместимы со старой DLL:

- `RoundlyPreview_UpdatePointer(handle, phase, xPx, yPx)`;
- `RoundlyPreview_TickMotion(handle, needsNextFrame)`.

Фазы совпадают с `MotionPointerPhase`: `Move=1`, `Down=2`, `Up=3`, `Leave=4`, `Cancel=5`, `CaptureLost=6`. QPC снимается внутри DLL. C# обнаруживает оба экспорта до первого использования. Если старой DLL один из них отсутствует, остаётся прежний `RoundlyPreview_UpdateCursor`; нажатие не имитируется.

`AppearancePage` отправляет фазы сразу, без coalescing Down/Up. Один обработчик `CompositionTarget.Rendering` живёт только пока `TickMotion` просит следующий кадр. После конечного кадра подписка снимается. `Unloaded`, `Dispose` и пересоздание панели вызывают `TeardownPreview`, снимают Rendering и очищают указатель.

## Готовые слои

`CaptureVisibleFrameAsBackdrop` больше не копирует освещённый кадр. Временно включается режим Clear без tint и без теней, поэтому сохраняется видимая смесь исходных фонов до оптики. Повторное использование такого снимка не применяет свет, фаску и RGB второй раз. GPU timing для служебного кадра отключается, счётчик кадров восстанавливается.

## Проверки

`SettingsProductTests` проверяет source-контракты 64/288 Б и offset 28/272, наличие обоих экспортов, null handle, неверную фазу, последовательность Move/Down/Up/Cancel, старый fallback по исходнику и симметричную подписку Rendering. Полные GPU readback, 8K strip и Fit→Tile выполняет D4 в `render_tests` и `measure_optics`.

## Границы

Общая сборка, `perf_gate`, live и установка в этот модуль не входят. Старая DLL проверена по ветке совместимости в коде и тесту отсутствия экспортов; запуск с физическим предыдущим бинарником остаётся отдельным caseId интегратора.
