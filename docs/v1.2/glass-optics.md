# v1.3 Liquid Glass: HLSL-оптика S1

Статус: итерация 2, роль S1, ветка `v1.3/liquid-glass`, база `3da1c6d`. Исправления FIX-A ограничены `roundly_glass.hlsl`, `tests/render_tests/optics_vectors.h` и этим документом. Wire, ABI, CMake, пороги, упаковка и live-среда не менялись.

**Результат.** Векторы Frost 49/50/51 приведены к `eval_quad`, HLSL синхронизирован с CPU-эталоном по торцу и угловой зоне, сохранены полосы яркости Liquid 0/50/100 на чёрном фоне и устранён видимый шаг smooth-min. Полный `roundly_render_tests.exe` прошёл с exit code 0; пороги тестов не ослаблялись.

## 1. Контракт GPU-фигуры

`GlassShape.flags` заменён на `uint32_t packedFlags` без изменения stride 64 Б:

| Биты | Значение |
|---|---|
| 0..7 | `wire.flags & 0xFF` |
| 8..15 | `round(255 * (1 - presence))` |
| 16..23 | `round(255 * hoverWeight)` |
| 24..31 | `round(255 * pressWeight)` |

Нулевые добавочные байты дают `presence=1`, `hoverWeight=0`, `pressWeight=0`. Верхние биты wire не используются. Декодирование выполняется только через `uint`; преобразования `float + 0.5` для флагов удалены.

`evalSceneSdf` возвращает `SceneSample`. Внутри группы `localUv`, размеры, радиус, presence и локальные веса смешиваются тем же `h`, что и расстояние. При противоположных нормалях вес крутого уклона плавно гасится по длине их суммы до нормализации. `Element` по-прежнему запрещает smin, разные группы не объединяются. Фигура с `presence=0` исключается из SDF, покрытия и тени. Дополнительное поле `blendActivity = max(h * (1 - h))` используется только для тонной компенсации шва Liquid и не входит в wire/ABI.

## 2. Линза и фокус

Для Liquid используются формулы §3.2 ТЗ:

- `R = max(0.5, 0.5 * minSidePx / dpi)`.
- `z = max(-d, 0) / dpi`, `w = min(13, 0.54R(1 + 0.12e))`, `u = saturate(1 - z/w)`.
- `T = min(11, min(0.49R, 0.82w))`.
- `f = saturate((gBlur - 1.2) / 8.8)`. Ручной `tintOpacity` не влияет на оптику.
- Один `refract(float3(0,0,-1), N, 1/1.48)`, предел смещения `0.42R`.
- `g=0` обнуляет преломление, параллакс и RGB; освещение остаётся.
- Продольная составляющая торца ослабляется по фактическому радиусу. Веса оси плавно зависят от аспекта: `longXWeight=S(0.02,0.2,aspect)`, `longYWeight=S(0.02,0.2,-aspect)`, `aspect=(w-h)/max(w,h)`. На равных сторонах оба веса нулевые.
- В угловой зоне малого радиуса `cornerGuard` снижает вклад фаски и `T`. Зона считается по `inner=max(halfSize-r,0)`, `qShape=abs(xDip)-inner`, `cornerZone=S(0,max(r,0.001),min(qShape.x,qShape.y))`. На ровных сторонах `cornerGuard=1`, включая случай `r<w`.

Фокус считается по `f`, `u` и presence. `blurPx` ограничен 26 физическими пикселями. На Frost 35 при 96 DPI эталонные значения: `0,440497 / 0,855688 / 1,985183 / 3,315346` DIP при `q=0,25 / 0,50 / 0,75 / 0,90`; split `0 / 0 / 0,367518 / 0,576084` px; blur `2,032980 / 2,032980 / 1,144775 / 0,688590` px.

Frost 49/50/51 используют ту же квадратичную кривую `eval_quad`, что и пресеты. Линейная интерполяция удалена из векторов S1.

| Frost | refraction | edgeWidth | dispersion | blur | saturation | tintOpacity | deltaY q=0,90 | split q=0,90 |
|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 49 | 0,726776 | 10,040000 | 0,304706 | 4,412440 | 1,030804 | 0,177020 | 2,822377 | 0,471153 |
| 50 | 0,720000 | 10,000000 | 0,300000 | 4,500000 | 1,030000 | 0,180000 | 2,783486 | 0,463010 |
| 51 | 0,713176 | 9,960000 | 0,295306 | 4,588440 | 1,029204 | 0,183020 | 2,742895 | 0,454512 |

CPU-sweep §3.3: 480 480 сечений, `R=6..60`, `H/P=0/1`, `dpi=1/1,25/1,5/2`, `e=-1/0/1`, шаг `q=0,001`. Максимальная положительная конечная разность `0,8895462543`, минимальная `-0,0396764055`, минимальный якобиан отображения `0,9603235945`. Инверсии на прямом участке нет.

## 3. RGB и источники

Split считается без множителя DPI и ограничен `0,85` px. R выбирается по `uvG - offset`, B по `uvG + offset`: синий канал дальше к центру. На градиенте без цветовых границ искусственная цветная рамка не добавляется.

RGB разрешён только при текущей пирамиде и, если участвует предыдущий фон, при бите 2 в `gAppearanceFlags.w`. Без blur SRV Liquid выполняет одну координатную выборку на участвующий источник; 9-tap fallback для Liquid не используется. Штатный 9-tap путь остальных материалов не изменён.

Экранные UV формируются до `gBackdropUvRect` и не сатурируются. Для каждого участвующего sharp/blur источника проверяется половина текселя; для пирамиды учитывается mip3. При выходе за данные уменьшается общий вектор сдвига, затем симметрично уменьшается split. Tile обходится через `frac`, ограничения non-tiled crop не заменяются растяжением.

## 4. Свет, тень и читаемость

Свет и линза используют одну нормаль. `F0=0,037461`, полувектор `K=normalize(normalize(float3(L,0.65)) + (0,0,1))`, экспонента ограничена 14..24. Блик и блик курсора объединяются через `max`. Дуга и контрдуга ориентированы по наружному SDF-градиенту. Каустика получает 25% уже выбранного линейного фона. Мениск и внутренняя тень суммарно ограничены 20%.

На чёрном фоне `bgY=0` тёмная тема получает небольшой тональный подъём, чтобы новые пресеты сохраняли проверенные полосы центра 16..24 / 32..46 / 52..68 кодов sRGB. Коэффициенты `0,0008 * S(0.20,0.35,f)` и `0,011 * S(0.50,1,f)` применяются только к тону, не меняют `tintOpacity`, `blur` или пресеты и затухают к `bgY=0,02`. На контрольном чёрном фоне центр Liquid 50 default даёт `32,5` кода, Liquid 100 default `52,4` кода.

В полосе smooth-min добавляется нейтральный подъём `0,003 * S(0.02,0.25,blendActivity) * presence * whiteHeadroom`. Он компенсирует изменение локальной глубины на шве, не меняет оптические векторы и не применяется вне Liquid. Контрольный шаг шва снизился с `3,928` до `2,928` кода luma при неизменном пороге теста `<3,0`.

 presence масштабирует смещение, фокус, tint, luminosity, отражения, дуги, тень и шум. Покрытие отдельно растёт по `smoothstep(0, 0.15, presence)`. При `presence=0` фигура не даёт ни покрытия, ни тени.

Hairline остаётся 1 физическим px, коэффициент Liquid снижен с `0,68` до `0,60`. Направленная модуляция и затемнение на светлом фоне сохранены. Шум статичен, привязан к `floor(px)`, даёт не более ±0,5 кода sRGB и масштабируется presence.

Финальный contrast clamp ослабляется только внутри внешних 2 DIP. За этой полосой защита глифов полная. Проверка headroom на нейтральном стенде прошла, но фактический контраст по маскам часов, языка и цветных значков остаётся задачей D4/S3.

**Отклонение от буквального коэффициента §3.4.** На ровной стороне `cornerBias=0`, поэтому `lerp(0,1,cornerBias)` обнулял обязательный блик и проваливало V03. В HLSL сохранён минимальный множитель на ровной стороне `0,35`: `lerp(0.35,1,cornerBias)`. На контрольном профиле Frost 35 FWHM блика составил 3 px при DPI 1.

## 5. Диагностика без debug-ветки

`PSMain` не содержит диагностической ветки. Для тестов добавлен отдельный entrypoint `PSDiagnosticOpticsMain`; Release CMake продолжает собирать только `VSMain` и `PSMain`.

Формат MRT, все цели `R32G32B32A32_FLOAT`:

| Target | Компоненты |
|---|---|
| 0 | `uvR.x, uvR.y, uvG.x, uvG.y` |
| 1 | `uvB.x, uvB.y, splitPx, blurPx` |
| 2 | `u, presence, coverage, gradWeight` |
| 3 | `F, specular, softArc, hairlineCoverage` |
| 4 | `caustic, meniscus, innerShadow, counterArc` |

Вне Liquid или при `d>=0` entrypoint возвращает нули. D4 должен компилировать этот entrypoint отдельно в тестовой цели, не подключая его к рабочему worker.

## 6. Проверки и артефакты

Команды выполнялись изолированно, без `build_all`, `perf_gate`, упаковки, установки и live:

```powershell
$vcvars = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvarsall.bat'
cmd.exe /c "`"$vcvars`" x64 && cmake --build build\x64-release --target roundly_render_tests"
.\build\x64-release\tests\render_tests\roundly_render_tests.exe
fxc /nologo /T vs_5_0 /E VSMain /O3 /WX /Fo final_vs.cso src\render\shaders\roundly_glass.hlsl
fxc /nologo /T ps_5_0 /E PSMain /O3 /WX /Fo final_ps.cso src\render\shaders\roundly_glass.hlsl
fxc /nologo /T ps_5_0 /E PSDiagnosticOpticsMain /O3 /WX /Fo final_diag.cso src\render\shaders\roundly_glass.hlsl
corner_harness.exe final_vs.cso final_diag.cso
git diff --check -- src/render/shaders/roundly_glass.hlsl tests/render_tests/optics_vectors.h docs/v1.2/glass-optics.md
```

Факты:

- CMake target `roundly_render_tests`: exit 0.
- Полный `roundly_render_tests.exe`: exit 0, `ALL RENDER TESTS PASSED`.
- `ShaderAndAll9Materials`: PASS; Liquid 0/50/100 default дают `20,7 / 32,5 / 52,4` кода luma, neutral `22,0 / 34,0 / 54,0`; шаг smooth-min `2,928` при пороге `<3,0`.
- `V13GpuOpticsReadback`: PASS; `samples=16`, `maxDeltaErrDip=0.0000`, `maxSplitErrPx=0.0000`, `maxBlurErrPx=0.0000`.
- Отдельный WARP corner harness: 5/5 PASS; максимальная ошибка delta `0,000006` DIP, split и blur `0,000000`. Проверены прямая сторона при `r=4<w`, сама угловая зона, квадрат и переход аспекта через равенство сторон.
- FXC: `VS=0`, `PS=0`, `DIAG=0`.
- Legacy optics: `diffPixels=0`, `maxChannelDiff=0`.
- `git diff --check`: exit 0.

Артефакты вне Git: `%TEMP%\roundly-v13\agents\FIX-A-work\` (`compute_fix_a.py`, `frost_curve_eval_quad.json`, `corner_harness.cpp`, `seam_harness.cpp`, CSO и логи render_tests).

## 7. Границы доказательства и риски

1. Аппаратный GPU Intel Arc 140V использован для render_tests, но `perf_gate`, полная матрица форм, Fill/Fit/Center/Stretch/Tile/Span, разные crop и crossfade с разными текстурами не проверялись. Это остаётся D4/интегратору.
2. WARP corner harness подходит для функциональной сверки формул, но не доказывает производительность.
3. Фактический контраст 4,5:1 по маскам глифов не доказан headroom фона. Нужны синхронные кадры до глифов и с ними.
4. Двумерная сетка, торцы, малые радиусы, squircle и разрывы групп не заменяются прямым CPU-сечением. Нужен полный V01/V05.
5. `cornerGuard=0,45` и straight-side specular floor `0,35` требуют визуальной калибровки на четырёх референсах.
6. `build_all`, `perf_gate`, упаковка и live не запускались. Проверены сборка целевого render test и полный набор render_tests. Итоговый SHA diff находится в отчёте `agents/FIX-A.md`.
