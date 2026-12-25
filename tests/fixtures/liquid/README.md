# Liquid Glass v1.3: векторы эталона D1

Каталог содержит независимые офлайн-векторы для оптики Liquid Glass v1.3
(`TASKS-v1.3.md`, разделы 3.1-3.3) и паритета C++/C#. Владелец зоны D1:
`src/shared/roundly_appearance.h`, `src/shared/roundly_presets.h`,
`src/settings/Models/AppearanceUiHelpers.cs`, `src/settings/Models/PresetCatalog.cs`.

## Файлы

- `profiles.json` - машинночитаемые векторы, рассчитанные независимой реализацией
  на Python по формулам ТЗ. Схема `roundly.liquid.profiles.v1`.
- `README.md` - этот файл.

## Что внутри `profiles.json`

| Блок | Содержание | Потребитель |
|---|---|---|
| `constants` | IOR 1.48, F0 0.037461, `T=0.82w` (legacy 0.90w), лимиты `w`, `T`, `delta`, `split`, `blur` | S1, D4 |
| `frostCurve` | Все 101 уровень Frost 0..100: `materialKind`, `refraction`, `edgeWidth`, `dispersion`, `blur`, `saturation`, `tintOpacity`, `rimDarkening`, `specularIntensity`, `specularSharpness`, `fresnel` | contracts_tests (C++), Settings tests (C#) |
| `profiles` | Контрольное сечение: прямая сторона 38 DIP, 96 DPI, `q=|x_short|/19`, `p=1`, `H=P=0`, `g=refraction`; значения `w/T`, `delta` на `q=0.25/0.50/0.75/0.90`, `split` на 0.90, `blur` в центре и на краю для Frost 0/35/50/100 | S1 (V01/V02), D4 |
| `monotonicity480` | Максимум конечной разности смещения по 480 сечениям: `R in {6,8,12,16,19,22,24,32,48,60}`, `H/P in {0,1}`, `dpi in {1,1.25,1.5,2}`, `e in {-1,0,1}`, `q=0..1` шаг 0.001, `g=1`, `blur=1.2`, `dispersion=0.55`, `p=1`; сравнение `T=0.82w` и `T=0.90w` | contracts_tests, отчёт D1 |
| `opticsSamples` | 21 полный вектор входа и выхода `evaluate_straight_side`: правый и левый край, центр, `q=0` шов, `g=0`, параллакс, отсутствие blur SRV, запрет RGB, crossfade без прошлой пирамиды, `dpi=2`, hover/press | S1 (сверка PS с CPU) |
| `geometrySamples` | Капсула (свой центр торца, AA снаружи), суперэллипс (насыщение `v` через `capLength`), smooth-min шов двух фигур с противоположными нормалями (`h=0.5`, гашение уклона) | S1, contracts_tests |
| `glintVectors` | `compute_liquid_motion_optics` и `set_liquid_external_glint_active`: непрерывные x/y/z, меняется только w | contracts_tests, S4 |
| `lumaVectors` | Адаптация P10/P50/P90 и итоговая `strokeOpacity`/шум для Frost 35 | contracts_tests, Settings tests |
| `resolverVectors` | Рецепт Liquid, ручной `tintOpacity`, custom, luma, Transparency off, High Contrast, effects disabled | contracts_tests, Settings tests |
| `normalizationVectors` | Границы `normalize_liquid_render_optics` / `NormalizeLiquidRenderOptics` для Liquid и неизменность не-Liquid | contracts_tests, Settings tests |

## Формулы эталона (кратко)

- `R = max(0.5, 0.5 * minSidePx / dpi)`, `z = max(-d, 0) / dpi`, `e = clamp((edgeWidth-10)/2, -1, 1)`.
- `w = min(13, 0.54 * R * (1 + 0.12e))`, `u = saturate(1 - z / max(w, 0.001))`.
- `T = min(11, min(0.49R, 0.82w))`; для 480 сечений проверяется и legacy `0.90w`.
- `f = saturate((blur - 1.2) / 8.8)`, `ice = smoothstep(0.35, 1, f)`.
- `v = capLength((x - clamp(x, -axis, axis)) / R, 1)`, `axis = max(a - R, 0)`.
  Для прямоугольного торца с `r < R` продольная компонента `v` умножается на `smoothstep(0, 1, r/R)`;
  вес оси плавно зависит от аспекта `(w-h)/max(w,h)`, поэтому при равных сторонах ось не
  переключается скачком.
  В угловой зоне при `r < w` вклад градиента фаски и `T` ослабляется множителем
  `cornerGuard = 1 - 0.45 * smallRadius * cornerZone`,
  `cornerZone = smoothstep(0, r, min(|x|-max(a-r,0)))`,
  `smallRadius = 1 - smoothstep(0, w, r)`; на ровных сторонах `cornerZone = 0`,
  поэтому множитель равен 1.
- `body = 0.78 v (1 - 0.28 |v|^2)`, `wDeep = min(24, 0.92 R)`, `uDeep = saturate(1 - z / max(wDeep, 0.001))`,
  `meniscus = uDeep^3 (3 - 2 uDeep)` (C2: value, first and second derivatives vanish at `uDeep = 0`),
  `bevel = 1.20 meniscus / max(0.45, 1 - 0.55 meniscus)`.
- `slope = body (1 + 0.05H - 0.38P) + grad * bevel * blendDamp * (1 - 0.16P) * gradWeight * cornerGuard`,
  `N = normalize(slope, 1)`. `u = saturate(1 - z / max(w, 0.001))` и `w` по-прежнему задают
  полосы освещения, дисперсии и размытия.
- `ray = refract((0,0,-1), N, 1/1.48)`, `g = saturate(refraction)`,
  `delta = capLength(p g (1 - 0.48 ice)(1 - 0.24P) T * cornerGuard * ray.xy / max(-ray.z, 0.15), 0.42R)`.
- `fog = smoothstep(0.25, 1, f)`, `ring = smoothstep(0.20, 0.78, u)`,
  `blurPx = clamp(p blur dpi lerp(0.62+0.38fog, 0.21+0.53fog, ring), 0, 26)`.
- `s = min(0.85, 1.55 clamp(dispersion, 0, 0.55)) smoothstep(0.15, 0.83, u)`
  `* (1 - 0.65 ice)(1 - 0.30P) smoothstep(0.15, 0.90, |delta| dpi) smoothstep(3, 8, w dpi) p`,
  `splitPx = s * smoothstep(0.06, 0.12, s)`.
- RGB доступен только при `allowRgb && hasBlurSrv && (!crossfadeActive || bothSourcesHavePyramid)`.
  Без blur SRV, при `g=0`, в центре и при `splitPx=0` выполняется одна координатная выборка.
- `offset = 0.5 * splitPx * U(delta) / dpi` в DIP: `R = uvShift - offset`, `G = uvShift`,
  `B = uvShift + offset`. На правом краю `delta.x < 0`, поэтому `B` смещается дальше к центру,
  чем `G` и `R`; на левом краю знаки зеркальны.
- Smooth-min: `h = saturate(0.5 + 0.5 (b - a) / k)`, расстояние `lerp(b, a, h) - k h (1-h)`.
  Тем же `h` смешиваются градиент, `rectSize`, `minSide`, локальные координаты, радиус,
  `squircleExp`, hover/press/presence. При противоположных градиентах длина суммы нормалей
  гасит вклад уклона (`gradWeight = smoothstep(0.02, 0.45, |mixN|)`) до нормализации. Smooth-min
  запрещён между разными `groupId` и при флаге Element (бит 1).

## Контрпримеры для ревью пары S1

1. **Знак B.** `bSampleShiftDip` уходит внутрь сильнее `delta`, `rSampleShiftDip` слабее;
   `|B| > |R|` при `splitPx > 0`. Проверяются правый и левый края (`frost35_q90`,
   `frost35_left_q90`).
2. **Насыщение торца.** У капсулы торец имеет собственный центр (`v.x = 9/19`, а не `90/19`).
   У суперэллипса `rawVLength = 1.190917`, после `capLength` `vLength = 1`,
   `delta <= 0.42R`.
3. **Отсутствие blur.** При `hasBlurSrv=false` или `allowRgb=false`, а также при crossfade
   без прошлой пирамиды `splitPx=0`, все три выборки совпадают с `delta`; `blurPx` остаётся
   расчётным, но RGB не включается. В центре и при `g=0` `splitPx=0`.
4. **Разрыв h.** В smooth-min шве двух фигур `h=0.5`, все поля смешаны тем же `h`,
   `gradWeight` гасит противоположные нормали; шаг по `h` и `localUv` ограничен на сетке.
   Разные группы и Element не сливаются.
5. **Шов при q=0.** В центре `delta=0`, `splitPx=0`; при `q=+-0.0001` смещения
   противоположны по знаку и равны по модулю, разрыва нет.

## Воспроизведение

- C++: `roundly_contracts_tests` читает `profiles.json` и пересчитывает все 101 уровень Frost,
  4 контрольных сечения, 480 сечений (`samplesPerSection=1001`), 21 вектор оптики,
  5 геометрических векторов, glint, luma, resolver и normalization.
- C#: `AppearanceResolver` и `PresetCatalog` сверялись с блоками `frostCurve`,
  `lumaVectors`, `resolverVectors`, `normalizationVectors` изолированным harness D1
  (1434 проверки, 0 ошибок). Постоянный C#-тест в `tests/settings_tests/SettingsProductTests.cs`
  добавляет владелец S4.
- Ожидаемые максимумы 480 сечений: `0.659239` при `T=0.82w` (R=8, e=1, dpi=1.25, H=P=0, q=0.597, канал B)
  и `0.687455` при `T=0.90w` (R=8, e=0, dpi=1.5, H=P=0, q=0.632, канал B).
- Light `minBackgroundY = 0.238` (поднят с 0.195): контраст к тёмным чернилам `#1A1A1A` >= 4.5:1, к `#000000` = 5.76:1.
- Флаг формы `kShapeFlagTextCorridor = 1 << 6` включает минимальный внутренний blur `4.5 * dpi` позади
  Clock/InputIndicator только при активном blur-пути (`hasBlur` и `blurPx > 0`).

## Границы

`profiles.json` не является результатом GPU, не подтверждает V01..V05 и live-сцену.
GPU-сверку и `optics_vectors.h` ведёт S1; C#-тесты и проводку нормализации в рендере ведёт S4.
