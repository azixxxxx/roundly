# B. Память и жизненный цикл рендера (v1.2)

Ветка `v1.2/wallpaper-memory`. База `main@3748a95`. Поток B: CPU-подготовка обоев вне цикла IPC, ограниченный расход памяти, байткод шейдеров без D3DCompiler в Release, лёгкий путь T0/T1 и освобождение GPU в простое.

Статус интеграции: B слит в `v1.2/integration`; изменения включены в общий worker. Актуальный итог и оставшиеся live-проверки: [INTEGRATION.md](INTEGRATION.md).

## Что изменено

### 1. Асинхронная CPU-подготовка обоев

- `WallpaperPrepQueue` (`src/render/wallpaper_baker.h/.cpp`): потокобезопасная очередь заданий. Хранит один активный WIC-decode и только последний запрос на каждый `monitorKey`; запрос для другого монитора сохраняет уже ожидающие задания. Новый запрос по активному ключу отменяет текущий decode через `std::atomic<bool>` и заменяет ожидающий снимок. Завершение отменённого, устаревшего по `topologyEpoch` или чужого по `requestSeq` задания отклоняется.
- `WallpaperPrepScheduler` (`src/render/render_worker_main.cpp`): один рабочий поток с `std::thread` и `std::condition_variable`. Снимок задания: `monitorKey`, `topologyEpoch`, `revision`, `widthPx`, `heightPx`, `edge`, `wallpaperGeneration`, `monitorRect`, `filePath`, `position`, `bgColor`, `taskbarWidthPx`, `taskbarHeightPx`, `blurMarginPx`, `lightweight`, `artificialDelayMs`.
- COM инициализируется на потоке декодирования (`ScopedComInit` на всю функцию `DecodeStripFromImageFileCpu`). Immediate context, SRV, Present и загрузка на GPU остаются на потоке рендера (`ProcessCompletedPreps`).
- Перед загрузкой на GPU и публикацией анализа проверяются `topologyEpoch`, `monitorKey`, `wallpaperGeneration == pipe.wallpaperGeneration + 1`, `edge`, размеры. Устаревший результат отбрасывается, прежний фон сохраняется.
- Событие завершения подготовки добавлено в `WaitForMultipleObjects`; `ProcessPendingTimersAndCrossfades` и цикл приёма IPC обрабатывают готовые задания без polling.
- Отмена выполняется при смене цели, изменении топологии, `ResetTaskbar` и остановке воркера. Искусственная задержка `--decode-delay-ms` прерывается по флагу отмены.
- Переход fade (`300 мс`) стартует после загрузки новых ресурсов на GPU: `crossfadeStartMs` устанавливается в момент применения нового `BakedWallpaper`.

### 2. ROI-декодирование, обзор и блочный fallback

- `decode_region_scaled_or_blocked` и `open_wic_frame` (`src/render/wallpaper_baker.cpp`):
  - Для крупных изображений (`> 16 МиБ` в BGRA) и режимов, отличных от `TILE`/`SPAN`, декодируется только область полосы панели с запасом `4 px` в исходном изображении через `IWICBitmapClipper` + `IWICBitmapScaler`, после чего полоса сэмплируется билинейно в координатах монитора.
  - Отдельно декодируется уменьшенный обзор (длинная сторона до `512 px`) для Mica-миниатюры и адаптивной палитры.
  - При отказе scaler (`decode_region_scaled_or_blocked`, `decode_image_bgra_cpu`) выполняется блочное копирование `copy_bgra_blocks`: полосы по `<= 4 МиБ`, проверка `stride`, переполнения и лимита буфера.
- Тестовый хук `WallpaperBaker::SetForceWicScalerFailureForTests` позволяет воспроизвести отказ scaler.
- Лёгкий путь `lightweight=true`: только обзор, анализ и Mica. Полоса и пирамида размытия не создаются и не загружаются. Используется, когда все пайплайны находятся в T0/T1 или рендер выключен. При переходе в T2 запрашивается полный decode.

### 3. Бюджет scratch и метки этапов

- `WallpaperBaker::kScratchBudgetBytes = 64 МиБ` (производная от целевого пика Private Bytes `<= 140 МиБ` и базовых `~76 МиБ` в §4).
- `EstimateDecodeScratchBytes` и `ValidateScratchBudget`: расчёт до аллокации; при превышении возвращается `E_OUTOFMEMORY`, прежний фон сохраняется.
- `WallpaperStageTimings` в `CpuBakedBackdrop`/`BakedWallpaper`: `decodeMs`, `resizeMs`, `analysisMs`, `blurMs`, `uploadMs`, `scratchBytes`, `peakScratchBytes`, `usedRoiDecode`, `usedOverview`, `usedBlockFallback`. Воркер пишет строку `WallpaperPrepApplied` в журнал.
- Крупные временные векторы освобождаются после декодирования и после загрузки результата на GPU (`cpu = {}`).

### 4. Топология мониторов

- `WallpaperBaker::ReconcileMonitorTopology` и `ReconcileTopologyAndStale` в воркере: сверка ключей пайплайнов с `EnumerateDisplayMonitors`, подтверждение отсоединения двумя проверками с задержкой `>= 500 мс`, удаление устаревших записей (освобождение SRV, поверхности и WGC), переназначение primary. Смена набора ключей увеличивает `topologyEpoch` и инвалидирует задания очереди.
- Проверка планируется после `WallpaperChanged`, изменения размера/края и смены топологии; в устойчивом состоянии таймеров нет.

### 5. T0/T1 лёгкий путь и освобождение GPU в простое

- `GlassRenderer::ReleaseIdleGpuResources`: освобождает текстуры/SRV обоев и crossfade, сохраняет устройство, swap chain, шейдеры и sampler для быстрого возврата T2.
- Воркер освобождает ресурсы при всех T0/T1 (или выключенном рендере), отсутствии crossfade и подготовки, после `idleReleaseMs` (по умолчанию `20000 мс`, флаг `--idle-release-ms`). При возврате T1/T2 запрашивается подготовка обоев.
- `GlassRenderer::QueryGpuResourceStats` считает активные пайплайны, поверхности, фоны и освобождения в простое.

### 6. Байткод шейдеров и кэш по устройству

- `src/render/CMakeLists.txt`: при конфигурации `fxc.exe` из Windows SDK собирает `VSMain` (`vs_5_0`) и `PSMain` (`ps_5_0`) из единственного `src/render/shaders/roundly_glass.hlsl` с `/O3 /WX` и генерирует `roundly_glass_embedded.h` с байткодом. Изменение HLSL запускает переконфигурацию и пересборку байткода.
- `GlassRenderer::CompileShaders`: в Release (`NDEBUG`) используется только встроенный байткод; `D3DCompile`/`D3DCompileFromFile` исключены, `d3dcompiler.lib` не линкуется в `roundly_render_lib` (только в тесты и не-Release конфигурации). Файл HLSL рядом с бинарником сравнивается с встроенным снимком; при совпадении `ShaderLoadedFromFile()` истинно.
- `DeviceShaderCacheState`: VS, PS и sampler создаются один раз на `ID3D11Device` и переиспользуются пайплайнами; запись удаляется после `Shutdown` последнего рендерера устройства. Константный буфер, shapes и GPU-запросы остаются на пайплайн.
- `SetShapes`: фиксированный массив `kMaxShapes` без кучи, сортировка пропускается, если группы уже упорядочены.

## Контракты и совместимость

- Публичные экспорты `roundly_render_api.h` и сигнатуры не изменены. После интеграции C `GlassParamsGpu` расширен до `288 Б` за счёт `motionOptics`; `GlassShapeGpu` остаётся `64 Б`.
- Схема IPC, `RoundlyConfigSnapshot` (`1804 Б`), `RoundlyLayoutFrame` (`2084 Б`) и 19 структур ABI не изменены.
- `BakedWallpaper`, `CpuBakedBackdrop` и `WallpaperJobSnapshot` расширены только внутренними полями; `DecodeStripFromImageFileCpu` получила параметры по умолчанию, старые вызовы совместимы.
- Новые флаги воркера: `--decode-delay-ms`, `--idle-release-ms`, `--tier t1`. Значения по умолчанию сохраняют штатное поведение.

## Проверки

- `tests/render_tests/render_tests.cpp`, тест `V12WallpaperMemory`: очередь подготовки (последний запрос на ключ, сохранение других мониторов, отмена, эпоха топологии), smoothstep crossfade, решение об освобождении в простое, 20 циклов сверки топологии, ROI-декодирование градиентного изображения `2600x1700`, блочный fallback при отказе scaler, бюджет scratch (включая оценку 8K), лёгкий путь и загрузка только Mica, отмена задержки, освобождение и восстановление GPU, кэш шейдеров по устройству, 20 циклов создания/удаления пайплайнов, отсутствие `d3dcompiler` в импортах Release-бинарников, изолированный воркер с задержкой `450 мс` (Ping отвечает до завершения decode, поколение анализа растёт после задержки).
- Штатные проверки: `scripts/build_all.ps1 -Arch x64 -RunTests` и `scripts/perf_gate.ps1 -SkipBuild -Arch x64 -IdleSeconds 15`.

## Ограничения и PENDING_LIVE

- Реальные live-сценарии на рабочем столе не выполнялись в параллельном раунде и помечены `PENDING_LIVE` для координатора:
  - 5 прогонов `perf_gate` на свободном GPU и 5 прогонов прогретой базы для медианы p95.
  - Замеры памяти T2 после 60 с покоя (цель WS `<= 70 МиБ`, частный WS `<= 14 МиБ`, Private Bytes `<= 80 МиБ`).
  - Замеры T0/T1 после освобождения GPU в простое (ориентир WS `34-48 МиБ`).
  - Серия `100` смен обоев и `60 с` покоя: пики WS `<= 120 МиБ`, Private Bytes `<= 140 МиБ`, прирост Private Bytes `<= 3 МиБ`, отсутствие роста числа pipeline.
  - 20 циклов подключения/поворота дисплея на реальном стенде; проверка удаления устаревших ключей после подтверждённого отсоединения TAP.
  - Наблюдение промежуточных кадров всех `300 мс` crossfade и задержка decode `450 мс` на живом рабочем столе.
  - Замер всех собственных GPU-ресурсов левой панели `48x1440` (`<= 2 МиБ` постоянно, `<= 3 МиБ` при переходе) и DXGI Dedicated/Shared/TotalCommitted.
  - Проверка возврата T2 после освобождения GPU в реальном воркере и штатного выхода воркера (согласование с D).
- Штатный `perf_gate` измеряет изолированный рендер; его результат не заменяет живые замеры двух процессов.

## v1.3 Liquid Glass: стенд, измерения и память (D4)

Раздел дополняет контракт v1.2 для ветки `v1.3/liquid-glass` (база `3da1c6d`). Пороги `perf_gate.ps1`, wire, VERSION и упаковка не менялись.

### Бюджет strip до выделения

- В `WallpaperBaker` добавлены `kStripBudgetBytes = 4 194 304 Б` (4 МиБ на монитор), `ValidateStripBudget`, `IsStripPlanWithinBudget`, `ComputeBlurredPyramidBytes` и `ComputeBackdropVramBytes`.
- `ComputeStripCropPlan` сначала строит номинальный план с запрошенным запасом 48 px. Если `texWidth * texHeight * 4 > 4 МиБ`, он:
  1. уменьшает запас до минимально допустимого `kMinStripBlurMarginPx = 32 px` без потери разрешения;
  2. если и этого недостаточно, равномерно уменьшает разрешение текстуры с сохранением физического прямоугольника полосы, пересчётом `taskbarUvInStrip` и записью `texelScale`, `budgetLimited`, `resolutionReduced`, `effectiveBlurMarginPx`.
- Контрольные числа: 4K `3840x144x4 = 2 211 840 Б`; 8K `7680x144x4 = 4 423 680 Б` превышает лимит, план становится `7680x136x4 = 4 177 920 Б` (запас 40 px); 8K с высокой панелью `7680x232x4 = 7 127 040 Б` уменьшается до `5890x178x4 = 4 193 680 Б` (запас 32 px); боковая 8K `242x4320x4 = 4 181 760 Б` (запас 42 px). Для 8K считаются отдельно blur `1 386 240 Б` (после downscale `1 388 452 Б`), Mica `36 864 Б`, сумма `5 601 024 Б` и `5 618 996 Б`; при crossfade одновременно живут две версии, поэтому бюджет считается на каждую.
- `DecodeStripFromImageFileCpu` проверяет `ValidateStripBudget(plan.vramBytes)` до открытия WIC и любых выделений. `UploadCpuBackdropToGpu` повторно отклоняет `> 4 МиБ` с `E_OUTOFMEMORY` до создания GPU-текстур и проверяет размеры пикселей/мипов. `ComputePreviewCropPlan`, `CreateSyntheticBackdrop` и `build_synthetic_cpu_backdrop` также ограничены 4 МиБ.
- Пиксельная выборка полосы использует физический `stripRectInMonitor` и коэффициенты `texToMonX/Y`, поэтому UV и анализ taskbar не зависят от уменьшения разрешения. `make_strip_taskbar_view` берёт область taskbar из `taskbarUvInStrip`, а не из предположения 1:1.

### UV, фоны и переключение Fit/Tile

- Проверены все 4 края, отрицательное начало монитора (`-7680,-100`), `ComputeStripUvRect` для полного монитора и pre-cropped полосы, `ComputeMicaUvRect`, `ComputeBackdropMicaUv` для synthetic/solid.
- На одном мониторе `640x480` с изображением `320x180` проверено переключение `DWPOS_FIT` → `DWPOS_TILE`: у Fit `v0=-1/6`, `v1=7/6`, нижняя строка получает цвет фона desktop; у Tile `u1=2`, `v1=480/180`, нижняя строка повторяет обои. Taskbar UV в обоих случаях равен `[0.5..1]` по вертикали.
- Solid и synthetic fallbacks сохраняют полный Mica UV и не превышают бюджет strip.

### GPU readback и интеграция тестовых заголовков

- В `tests/render_tests/render_tests.cpp` подключены `worker_motion_cases.h` (S2) и `optics_vectors.h` (S1). Для S2 вызывается `run_worker_motion_cases()`; для S1 проверяются `kStraightSide`, `kFrostCurve`, `kPackedFlags`.
- Добавлен `OpticsDiagnosticHarness`: компилирует `VSMain` и `PSDiagnosticOpticsMain` из `roundly_glass.hlsl` во время теста, рисует в 5 float MRT `R32G32B32A32_FLOAT` и читает их staging-копией. На 16 сечениях Frost 0/35/50/100 при `q=0.25/0.50/0.75/0.90` сверяются UV R/G/B, `splitPx`, `blurPx`, центр в покое (`<=0,05 DIP`), `g=0`, отсутствие blur SRV, независимость от ручного `tintOpacity`, `presence=0`, не-Liquid материалы и декодирование `packedFlags` (включая `0x80FE7F3F`). Допуски V01: `0,15 DIP` в теле и `0,35 DIP` при `q=0,90`; V02: `0,08 px` для split.
- Отдельный тест `V13S4GpuDataControlExamples` проверяет контрпример пары: перестановку групп с разными весами через `SetShapes(..., ShapeVisualState*)` (результат совпадает с отсортированным входом) и максимум битов wire (`0xFFFFFFFF` даёт тот же кадр, что `0x3F`).
- Прежний тест `V12MotionRenderContracts` обновлён: `SetExternalGlintActive(true)` сохраняет непрерывные `x/y/z` и меняет только `w`; `false` возвращает `w=1`; `SetMotionOptics(0,0,0,false)` явно обнуляет все компоненты.

### Замеры и обязательные метрики

- Штатные бенчмарки сохранены: 24 SDF 2880x96 (12 прогревочных и 120 измеряемых кадров, `avg<2,0 мс`, `p95<=1,2 мс`), 64 SDF 3840x96 (`p95<3,5 мс`), crossfade 2880x96 (`p95<3,0 мс`). В их строки добавлены `median`, `frames` и сырые `[SAMPLES]`.
- Добавлены отдельные сцены G04: `OpticsFrost0/35/100_2880x96`, `OpticsHoverPress_2880x96`, `OpticsMorph_2880x96`, `OpticsTwoPyramids_2880x96`, `OpticsNoBlur_2880x96`, `OpticsMoving64_3840x96` (12 прогревочных и 120 измеряемых кадров каждая, минимум 60 валидных GPU-замеров).
- `scripts/measure_optics.ps1` требует все 11 сцен, сырые `[SAMPLES]`, `bench3`, Liquid 0/50/100% и строки `StripBudget8K` / `StripBudgetDownscale` с точными байтами. Отсутствующая или нулевая/NaN метрика завершает проверку ошибкой; неверная арифметика бюджета, формата или порядка статистик также отклоняется.
- `tests/script_tests/measure_optics_tests.ps1` расширен до 9 случаев: полный набор, отсутствие bench24, изменённый формат, отсутствие Liquid 100%, отсутствие сцены Frost 35, отсутствие StripBudget8K, отсутствие сырых сэмплов, нулевой GPU-замер, неверный бюджет. Полный набор дополнительно проверяет JSON (11 сцен, 124 сэмпла, точные байты, медиана).

### Результаты изолированных проверок D4

- `pwsh -NoProfile -File tests\script_tests\measure_optics_tests.ps1`: exit 0, 9/9 PASS.
- `roundly_render_tests.exe` из `build/x64-release/tests/render_tests` (изолированно, без Explorer): `V13WallpaperStripBudgetAndUV` PASS, `V13OpticsScenes` PASS, `V13S4GpuDataControlExamples` PASS, `[worker-motion] PASS`.
- На момент отчёта остаются сторонние для зоны D4 сбои: `ShaderAndAll9Materials` (Liquid 50% default `luma=31,6` при полосе 32..46), `V12MotionRenderContracts` (Ready после первого кадра в worker), а также несовпадение `kFrostCurve` S1 (линейная интерполяция 49/51 вместо `eval_quad`). Подробности в отчёте `agents/D4.md`.

### Остаточные риски

- При downscale 8K `texelScale` записывается в план и timings, но renderer не имеет отдельного uniform для LOD-сдвига: выборка идёт по UV и встроенной пирамиде уменьшенной текстуры. Для 8K с панелью 96 px обычно достаточно уменьшения запаса до 40 px без downscale; сцена с высокой панелью требует визуальной проверки на живом стенде.
- Снимок `CaptureVisibleFrameAsBackdrop` и память T1/T2 на живом рабочем столе в этой итерации не измерялись; проверка памяти L07 остаётся за интегратором.
- Пять прогретых прогонов базы и кандидата на одном адаптере, `perf_gate` и `build_all` выполняет интегратор после раунда.
