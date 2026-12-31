# astro-core / astro-cli (прототип M0–M3)

Отдельный астро-движок для дипская на Bayer-камерах (целевая — Sony A7 III): **host-движок C++17 + LibRaw и Android-приложение (экран «Астрофото», JNI)** с CPU-, Vulkan Compute- и OpenGL ES 3.1 Compute-бэкендами: сканирование сессии, авто-роли, CFA-калибровка, регистрация по звёздам (poly2), canvas-first bicubic-сложение, профили «Быстро/Стандарт/Максимум», HDR по группам экспозиций, DBE, проявка (Asinh/MTF/GHS), шумоподавление/резкость и экспорт TIFF16/PPM. RawSpeed, панорамы, Bayer drizzle, X-Trans и нейродемозаика — следующие этапы, см. [../docs/ASTRO_ROADMAP.md](../docs/ASTRO_ROADMAP.md).

## Сборка (Linux)

Зависимости: CMake ≥ 3.16, C++17-компилятор, системный LibRaw (`libraw-dev`, заголовки также лежат в `third_party/libraw`), pthread, JSON `nlohmann/json.hpp` (в `astro/third_party/`). Опционально: Vulkan (`libvulkan-dev`, `glslc`; без `glslc` используется закоммиченный SPIR-V заголовок) и EGL/GLES 3.1 (`libegl-dev`, `libgles-dev`). Если GPU-заголовков/библиотек нет, движок собирается с CPU-fallback.

```bash
cmake -S astro -B astro/build -DCMAKE_BUILD_TYPE=Release
cmake --build astro/build -j 8
```

При конфигурации CMake печатает, какие бэкенды включены (`Vulkan compute enabled`, `OpenGL ES 3.1 compute enabled`). Бинарник: `astro/build/astro-cli` (без аргументов печатает справку).

## Быстрый старт на тестовом пакете

```bash
# 1. Сканирование папки с RAW (--content декодирует каждый файл и считает статистику для авто-ролей)
astro-cli scan Samples/AstroPack/Архыз/1 -o /tmp/astro/ark1.json --content
# → lights=153, darks=71 (группа 19: 31 лайт M31 + 30 дарков; группа 16: 29 лайтов + 30 дарков)

# 2. Полный прогон по группе 19 (M31, 31 лайт + 30 дарков по совпадению выдержки/ISO)
astro-cli run /tmp/astro/ark1.json --out /tmp/astro/m31 --group 19 --limit 31 --dark match
# GPU выбирается автоматически: Vulkan → GLES → CPU (median всегда CPU)
# → m31/master.f32 + master.json (линейный CFA-мастер), master.tif (16 бит), master.ppm (8 бит)

# 3. Явный бэкенд / профиль «Быстро» (15 лайтов, 8 дарков, 2x bin, mean, выход 2560 px)
astro-cli run /tmp/astro/ark1.json --out /tmp/astro/m31_fast --group 19 --profile fast
astro-cli run /tmp/astro/ark1.json --out /tmp/astro/m31_vk --group 19 --limit 31 --dark match --register poly2 --backend vulkan

# 4. HDR по двум группам экспозиций в одной канве (M31: ISO 25600 + ISO 51200, 27+31 кадров)
astro-cli run /tmp/astro/ark1.json --out /tmp/astro/m31_hdr --groups 16,19 --register poly2

# 5. Перепроявка из готового мастера с другими параметрами (быстро, без повторного стека)
astro-cli develop /tmp/astro/m31/master.json --out /tmp/astro/m31/neutral.tif \
    --preview /tmp/astro/m31/neutral.ppm --wb neutral --stretch auto --asinh 30 --max-edge 2560
```

## Команды

| Команда | Назначение |
|---|---|
| `inspect <raw...>` | метаданные RAW и статистика линейного CFA (размер, CFA, white, black, flip, preMul, rgbCam) |
| `scan <path> -o <manifest.json> [--content]` | скан RAW, авто-роли (lights/darks/flats/bias) и группы по выдержке/ISO; `--content` добавляет медиану/p99 CFA |
| `role <manifest.json> <role> <pattern...>` | вручную назначить роль по fnmatch-шаблонам имён |
| `stack <manifest.json> --out <dir> [options]` | калибровка + регистрация + canvas-first сложение в `master.f32`/`master.json` |
| `develop <master.json> --out <file.tif> [--preview <file.ppm>]` | проявка мастера в sRGB TIFF16 + PPM8 (опционально `--max-edge N`) |
| `run <manifest.json> --out <dir> [stack/develop options]` | `stack` + `develop` одной командой |

Основные опции `stack`/`run`:
- `--group <id>` / `--groups <id1,id2,...>` — одна группа или HDR-смешивание нескольких групп в общей канве;
- `--profile fast|standard|max` — профиль обработки (см. ниже); явные флаги важнее профиля;
- `--limit <N>` — первые N лайтов (для HDR — на каждую группу);
- `--method mean|median|sigma` (по умолчанию sigma), `--kappa <K>` (2.5), `--iterations <N>` (1);
- `--register none|similarity|poly2|poly3` (similarity), `--tol <px>` (3.0);
- `--dark match|all|none`, `--flat match|all|none`, `--bias all|none`, `--no-hotpixels`;
- `--backend auto|cpu|vulkan|gles` (auto = Vulkan → GLES → CPU; median поддерживается только CPU);
- `--pause-ms <N>` — пауза между кадрами/полосами (тепловой троттлинг, 0 = выкл.);
- `--strip <rows> --threads <N>` (CPU-бэкенд), `--keep-cache` — оставить кэш откалиброванных кадров;
- `--wb camera|neutral|none` (neutral), `--stretch auto|asinh|linear|mtf`, `--asinh <K>` (30), `--mtf <m>` (0.35), `--dbe` (убрать градиент/виньетку), `--black <x>`, `--white <y>`, `--max-edge <N>`.

## Профили (M3, CPU/CLI)

| Профиль | Что делает |
|---|---|
| **fast** («Быстро») | до 15 лайтов; калибровка по ≤8 кадрам каждого типа; Bayer-совместимый bin 2× (например, 3012×2012); регистрация similarity; сложение mean; выход проявки обрезается до 2560 px по длинной стороне |
| **standard** | все лайты, полное разрешение, similarity, sigma-clipped mean (κ=2.5, 1 итерация), авто-бэкенд |
| **max** («Максимум») | все лайты, полное разрешение, poly2, sigma-clipped mean (κ=2.5, 2 итерации), авто-бэкенд; Bayer drizzle/нейродемозаика — M5 |

## GPU-бэкенды (M3)

- **Vulkan Compute — основной** (`core/src/stack_vulkan.cpp`, шейдер `core/shaders/stack.comp` → SPIR-V). Один compute-шейдер на `6024×4024` канву делает same-color Bayer Catmull-Rom bicubic warp (подобие/полином 2/3) в float без квантования в uint16, накапливает статистику (mean, sigma-clipped mean с 1–N итерациями) в SSBO-буферах; кадры загружаются по одному, аккумуляторы и параметры — host-visible coherent память (на UMA выбирается `DEVICE_LOCAL|HOST_VISIBLE|HOST_COHERENT`).
- **OpenGL ES 3.1 Compute — резерв** (`core/src/stack_gles.cpp`, `core/shaders/stack_gles.comp`): тот же алгоритм через EGL/GLES3.1 compute, offscreen pbuffer-контекст (работает и на Android).
- **CPU — обязательный fallback**; поддерживает все методы, включая median (GPU поддерживает mean и sigma-clipped mean).
- **Выбор:** `auto` пробует Vulkan, затем GLES, затем CPU; явный `--backend` возвращает ошибку, если бэкенд недоступен/не поддерживает метод. В `master.json` пишутся `backend`, `backend_info`, `backend_requested`.
- **Память:** full-res 24 МП: ~528 МБ GPU-буферов (frame + 5 float/uint аккумуляторов на 24.2 МП) + мастер; на OnePlus 12 (16 ГБ) работает. Для «Максимум»/мобильного стоит оптимизировать (strip-based/переиспользование), пока это прототип.
- **Численная точность:** GPU (float) vs CPU (double) на M31: NaN-позиции совпадают, средняя разница ~1e-6, p99.99 ~8e-4 (отличия в редких пикселях у порога sigma-clipping); на синтетическом тесте maxDiff ≤6e-6 и совпадение счётчиков.

## HDR по группам экспозиций (M3)

`--groups id1,id2,...` (например, `16,19` для M31 ISO 25600 и ISO 51200):
1. Каждая группа калибруется своими дарками/флэтами (совпадение по ISO/выдержке) и складывается **в общую канву** (референс — кадр из самой большой группы; все кадры всех групп регистрируются к нему).
2. Слои складываются раздельно (mean/sigma, выбранный backend), затем смешиваются линейно: значения приводятся к чувствительности `exposure × ISO` первой группы, вес пикселя = число кадров × плавный headroom-фактор (насыщенные пиксели даунвейтятся, чтобы ядро/яркие области добирались из группы с меньшим усилением/большей ёмкостью).
3. Результат — обычный линейный `master.f32` + `master.json` с `hdr: true`, списком групп, масштабами и таймингами; проявка/экспорт не меняются.
4. Тест на M31: группы 16 (29 лайтов ISO 25600 + 30 дарков) и 19 (31 лайт ISO 51200 + 30 дарков), 27+31=58 кадров в общей канве; `scale_to_reference` 1.0 и 0.5. Результат — [../docs/astro/m31_hdr_preview.jpg](../docs/astro/m31_hdr_preview.jpg).

## Проверено на реальных данных

Серия **M31** (`Samples/AstroPack/Архыз/1`, группа 19: 31 лайт 30 с ISO 51200 + 30 дарков, Sony A7 III):

- Калибровка: 30 дарков, 547 горячих пикселей, 24–29 с (включая master dark и калибровку 31 лайта).
- Регистрация (обновлено): **31/31** лайтов, 140/140 inliers, `poly2`, RMS **0.17–0.33 px** (~0.2 px), 3.4 с. Детектор держит 4000 ярких звёзд для RANSAC (устойчиво к разной прозрачности кадров), а уточнение подобия/полинома идёт по не пересвеченным звёздам (`rawPeak < 0.9`) с робастным отсечением выбросов. CPU- и Vulkan-мастер с bicubic совпадают: mean diff 5e-7, p99.99 6.6e-4 (различия float/double на границе sigma-clipping).
- Сложение 31 кадр, sigma κ=2.5, Vulkan на host (AMD Radeon Renoir APU): 3.1 с в первом прогоне; CPU: 4.7–5.5 с; GLES: 6.5 с (на host GLES медленнее из-за синхронизации после каждого кадра; на Adreno 750 GLES близок к Vulkan). В HDR-прогоне (после 70 с CPU-калибровки) GPU-время выросло до 14–16 с на группу — тепловой/энергетический троттлинг APU; на телефоне замеры см. ниже.
- Проявка: 3–4 с, WB neutral (R≈2.44, B≈1.70), TIFF16 145 МБ.
- **Профиль fast** на M31: 15 лайтов, 8 дарков, bin 2× (3012×2012), регистрация 0.44 с, сложение mean Vulkan 0.22 с, проявка 2560×1710 за 0.67 с; полный прогон на host — **11.1 с** (калибровка 10.4 с). Превью: [../docs/astro/m31_fast_preview.jpg](../docs/astro/m31_fast_preview.jpg).
- **HDR M31** (`--groups 16,19`, poly2, Vulkan): 27/29 + 31/31 кадров, калибровка 70.7 с, регистрация 22.8 с, сложение групп 30.5 с, всего 125 с на host; визуально чистый результат без артефактов краёв. Превью: [../docs/astro/m31_hdr_preview.jpg](../docs/astro/m31_hdr_preview.jpg).

Дополнительно:
- **Звёздное поле `Архыз/2`, `DSC00343..347` (5 лайтов 30 с ISO 6400, 55 мм f/1.8), `--register poly2`:** 139–140 инлайеров из 140, RMS 0.38–0.47 px; полный прогон 5 кадров — 4.9 с. Кадры сильно засвечены дымкой/градиентом (flats нет), но регистрация по звёздам точная.
- На первом прогоне без классификации дарков 30 дарков `DSC00621..650` попали в регистрацию и ожидаемо не зарегистрировались (нет звёзд) — после эвристики `p99 < 0.02` они классифицируются как Darks.
- **Android, OnePlus 12 (Snapdragon 8 Gen 3, Adreno 750, Vulkan 1.3, GLES 3.2):** `astro/android/bench_gpu.cpp` (сборка `astro/android/build_bench_android.sh`), синтетическая канва 6024×4024, 8 кадров, sigma κ=2.5:
  - mean: CPU 2.23 с, **Vulkan 0.84 с** (2.7×), GLES 1.03 с;
  - sigma: CPU 2.49 с, **Vulkan 1.08 с** (2.3×), GLES 1.33 с;
  - Vulkan/GLES результаты совпадают с CPU: NaN-позиции 0, maxDiff 3.8e-4 (норм.), meanDiff 4e-7; оба GPU-бэкенда реально работают на Adreno 750.
- **Полный `astro-cli` на OnePlus 12 (Android arm64, NDK r28c, LibRaw static, Vulkan 1.3, Snapdragon 8 Gen 3 / Adreno 750):**
  - `--profile fast` на M31 (15 лайтов + 8 дарков, bin 2×, mean, Vulkan): калибровка ~8.2 с, регистрация 0.52 с (15/15, 137–140/140 инлайеров), сложение 3012×2012 **0.28 с**, master total 9.05 с, проявка 2560×1710 1.06 с — полный прогон **~10.1 с** (цель профиля ≤ 3 мин подтверждена; без учёта копирования файлов на телефон).
  - `--profile standard` на M31 (31 лайт + 30 дарков, poly2, sigma κ=2.5, Vulkan, полное 6024×4024): калибровка ~20.1 с, регистрация 5.0 с (31/31), сложение **2.74 с**, master total 27.85 с, проявка 24 МП 7.6 с — полный прогон **~35.5 с** (ориентир «Стандарт» 10–20 мин перевыполнен на порядок для CPU+GPU ядра без JNI/UI).
- **Планшет OnePlus OPD2415 (Snapdragon 8 Elite SM8750P / Adreno 830, 16 ГБ, 1272da1d), тот же Android `astro-cli`:**
  - `--profile fast` mean Vulkan: калибровка 6.98 с, регистрация 0.51 с, сложение 3012×2012 **0.19 с**, master total 7.72 с, проявка 2560×1710 0.65 с — полный прогон **8.37 с** (на ~20% быстрее телефона).
  - `--profile fast --method median` (auto → CPU fallback): калибровка 7.51 с, регистрация 0.80 с, сложение 3012×2012 **0.85 с** (backend=cpu), master total 9.22 с, проявка 1.46 с — полный прогон **10.68 с**. Результат — корректный median-стек (отличается от mean, как и ожидается: median устойчивее к выбросам, но шумнее mean).
  - `--profile standard` (31 лайт + 30 дарков, poly2, sigma, полное 6024×4024, Vulkan): калибровка 16.67 с, регистрация 5.01 с (31/31), сложение **2.14 с**, master total 24.05 с, проявка 24 МП 2.87 с — полный прогон **26.92 с** (на ~24% быстрее телефона; сложение в 1.28× быстрее, проявка в 2.65×).
  - **Median:** на планшете, как и на телефоне, median поддерживается **только CPU-бэкендом** (`--backend cpu` или `auto` → CPU fallback); явный `--backend vulkan|gles` с `--method median` возвращает ошибку. Оба GPU (Adreno 750 и 830) поддерживают Vulkan/GLES compute, так что это ограничение текущей реализации GPU-шейдера, а не железа (GPU-медиана требует отдельного шейдера сортировки/выборки). Синтетический 24 МП×8 median на CPU: планшет 1.75 с (mean CPU 1.25 с, sigma CPU 1.48 с). На телефоне прямой замер median не сделан (телефон был отключён при замере планшета); по соотношению CPU-скоростей ожидаемо ~1.7× медленнее планшета.

### Сравнение GPU-бенчмарка: телефон vs планшет

`astro-gpu-bench`, синтетическая канва 6024×4024, 8 кадров (время в секундах):

| Метод / бэкенд | OnePlus 12 (Adreno 750, 8 Gen 3) | Планшет OPD2415 (Adreno 830, 8 Elite) | Ускорение планшета |
|---|---|---|---|
| mean / CPU | 2.23 | 1.25 | 1.79× |
| mean / Vulkan | 0.84 | 0.66 | 1.27× |
| mean / GLES | 1.03 | 0.685 | 1.50× |
| sigma / CPU | 2.49 | 1.48 | 1.69× |
| sigma / Vulkan | 1.08 | **0.625** | 1.73× |
| sigma / GLES | 1.33 | 0.808 | 1.65× |
| median / CPU | не мерялось (телефон отключён) | 1.745 | — |
| median / Vulkan, GLES | **не поддерживается** (CPU only) | **не поддерживается** (CPU only) | — |

Корректность на планшете та же, что на телефоне: `nanMismatch=0`, `maxDiff=3.78e-4`, `meanDiff=4e-7` для GPU mean/sigma; `median` через `auto` даёт точное совпадение с CPU (`maxDiff=0`, счётчики совпадают).

## Android CLI (экспериментально, M3)

Полный `astro-cli` собран под Android arm64-v8a (NDK r28c, `ANDROID_PLATFORM=android-29`) с Vulkan/EGL/GLES3 и статическим LibRaw (исходники `third_party/libraw` без `USE_JPEG`/`USE_ZLIB`; для ARW этого достаточно):

```bash
cmake -S astro -B astro/build_android \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DCMAKE_BUILD_TYPE=Release \
  -DASTRO_RAW_LIBRARY:FILEPATH=/path/to/libraw_arm64.a
cmake --build astro/build_android -j 8
adb push astro/build_android/astro-cli /data/local/tmp/astro_m31/astro-cli
# манифест с относительными путями и RAW-файлами — в /data/local/tmp/astro_m31/
adb shell 'cd /data/local/tmp/astro_m31 && ./astro-cli run manifest.json --out out_fast --profile fast'
```

Бинарник не требует `libc++_shared.so` (CMake NDK линкует STL статически); работает на `/data/local/tmp` без root. Это основа для JNI-интеграции M4.

## Android GPU benchmark (M3)

```bash
astro/android/build_bench_android.sh /tmp/astro-gpu-bench-arm64
adb push /tmp/astro-gpu-bench-arm64 /data/local/tmp/astro_bench_bin
adb push "$ANDROID_NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so" /data/local/tmp/libc++_shared.so
adb shell 'cd /data/local/tmp && chmod +x astro_bench_bin && LD_LIBRARY_PATH=/data/local/tmp ./astro_bench_bin /data/local/tmp/astro_bench 8 6024 4024'
```

Бинарник сам генерирует синтетический кадр (градиент + звёзды + шум), прогоняет CPU/Vulkan/GLES и печатает времена и расхождения. Это отдельный бенчмарк для проверки GPU-ядер на устройстве до интеграции Android-приложения (M4).

## M5-дополнения (частично)

- **DBE (`--dbe`, в приложении включён по умолчанию):** модель фона по каналам CFA = глобальный робастный кубический полином + локальная сетка узлов **25×17** по медианам окон (приграничные узлы — из тонких полос у края). Узлы, поднятые галактикой/туманностью, отбраковываются **совместно по всем каналам** и заполняются гармонической интерполяцией от соседних валидных узлов (без цветных пятен); значение в пикселе — билинейная интерполяция. Вычитается из CFA до WB/матрицы; допускаются отрицательные значения и отрицательная чёрная точка. На M31 фон ровный и нейтральный, края не подсвечиваются.
- **Демозаика и цвет:** MHC (Malvar-He-Cutler) с цветовыми разностями, **без обрезки отрицательных значений** (устранены зелёный фон и пурпурный оттенок галактики); восстановление пересвеченных ядер (десатурация по маске сырого CFA — белые, а не пурпурные звёзды/ядро); нейтральный WB с 35%-м доворотом к дневному камерному балансу (тёплая галактика при нейтральном фоне) и пост-нейтрализацией фона в линейном sRGB; авто-чёрная точка `med − 1.1σ`.
- **Финишная проявка и локальные маски (по умолчанию включена, настраивается в UI и CLI):** потоковый (ring-buffer, ~10 МБ) пост-процесс после растяжки/кодирования в sRGB. Критерии масок и эффекты:
  - **Маска галактики/туманностей:** кадр делится на блоки 16×16 px (выборка через пиксель, до 64 значений); в каждом блоке берётся **30-й перцентиль** яркости `Y = 0.299R + 0.587G + 0.114B` (отсекает звёзды, сохраняет диффузное свечение). Уровень неба — медиана блочных значений. Превышение нормируется порогами `lo = 0.030 / sens`, `range = 0.070 / sens` и переводится в `m = smoothstep(clamp((val − sky − lo)/range))`; сетка сглаживается 3×3 и билинейно интерполируется в пиксели. `sens` — «Чувствительность маски» (`--mask-sensitivity`, 0.5–2.0, дефолт 1.0; больше — шире маска, меньше — только яркие структуры). Маска `m` управляет: (а) шумодавом яркости — внутри маски остаётся сырая яркость (`m·Y_raw`), снаружи — билатеральное 9×9 (`σ_space=4.0`, `σ_range=0.141` в гамма-яркости 0..1) с силой `lumaDenoise`; (б) многомасштабным усилением деталей **только внутри маски**: fine unsharp σ=1.0 px с весом `m^1.5` и силой `sharpen` (дефолт 2.0, диапазон 0–4), wide σ=2.5 px `sharpenWide` (0.35, 0–1.5), локальный контраст (box 33×33 ≈ σ 9.5 px) `localContrast` (0.28, 0–1).
  - **Маска звёзд:** для пикселей вне маски галактики (`m < 0.5`) яркостный гейт `st = smoothstep((Y_base − (sky + 0.11)) / 0.12)` — т.е. плавно от +0.11 до +0.23 гамма-яркости выше уровня неба; вес `(1−m)·st`. Управляет только fine-резкостью звёзд `starSharpen` (`--star-sharpen`, дефолт 0.4, 0–1.5); фон неба не шарпится.
  - **Небо (без подсветки маской):** вне маски галактики применяется билатеральный шумодав яркости; сила `lumaDenoise` (`--luma-denoise`, 0–1, дефолт 1.0; 0 — выключен).
  - **Цвет:** шумодав хроматичности — **не маскированный**, глобальный разделимый гауссов фильтр по `Cb=B−Y`, `Cr=R−Y` с σ = 5.0·`chromaDenoise` (`--chroma-denoise`, 0–1, дефолт 1.0); насыщенность — глобальный множитель `saturation` (`--saturation`, дефолт 1.15, диапазон 0.5–2.0).
  - **Предпросмотр масок:** флаг `--show-masks` в CLI или чип «Показать маски» в приложении; обработанный кадр затемняется до 55%, зелёным (alpha 0.60·m) подсвечивается маска галактики/туманностей, синим (alpha 0.65·st) — маска звёзд, без подсветки остаётся небо. В приложении внизу превью показывается легенда; экспорт всегда идёт без оверлея (для превью и экспорта формируются отдельные JSON-опции). Примеры: CLI-оверлей [../docs/screenshots/astro_masks_preview.jpg](../docs/screenshots/astro_masks_preview.jpg), экран приложения с оверлеем и легендой [../docs/screenshots/astro_masks_ui.jpg](../docs/screenshots/astro_masks_ui.jpg), панель «Маски и детализация» [../docs/screenshots/astro_masks_controls.jpg](../docs/screenshots/astro_masks_controls.jpg).
  - **UI:** чип «Маски и детализация» раскрывает ползунки: Резкость галактики, Контраст деталей, Локальный контраст, Резкость звёзд, Чувствительность маски, Шумодав фона, Шумодав цвета, Насыщенность; чип «Показать маски» включает оверлей. Те же параметры доступны в CLI (`--sharpen`, `--sharpen-wide`, `--local-contrast`, `--star-sharpen`, `--mask-sensitivity`, `--luma-denoise`, `--chroma-denoise`, `--saturation`, `--show-masks`) и JNI (`sharpen`, `sharpen_wide`, `local_contrast`, `star_sharpen`, `mask_sensitivity`, `luma`, `chroma`, `saturation`, `show_masks`).
  - На M31 31 кадр на 1:1: шум неба Yσ 5.4 против 5.3 у ручной обработки, чёрных провалов 0%, цвет диска `[72,70,66]` против `[68,67,64]`; сравнение — [../docs/screenshots/astro_compare_current.jpg](../docs/screenshots/astro_compare_current.jpg).
- **Растяжки:** Asinh (авто/ручной K), MTF (`--stretch mtf --mtf <m>`), **GHS** (`--stretch ghs --ghs-d --ghs-b --ghs-sp --ghs-lp --ghs-hp`, формула Generalized Hyperbolic Stretch с shadow/highlight protection; чип «GHS» и ползунки D/SP/b в приложении), линейная.
- **Потоковый RGB16 и TIFF16:** `developMasterToRgb16` → JNI `nativeAstroExportTiff` → `ImageExporter.publishFile`; fast 2560×1710 ≈26 МБ, standard 6024×4024 ≈145.4 МБ; проверено ImageMagick.
- **Сохранение/список сессий и оценка времени/кэша (Android):** после успешного `nativeRun` сервис переносит каталог результата из `cacheDir/astro/run_*` в `filesDir/astro_sessions/<id>/` (`master.f32`, `master.json`, `session.json` с метаданными и summary) через `AstroSessionStore`; хранятся **3 последние сессии**, старые удаляются LRU, общий объём показывается в UI. В окне настройки «Сохранённые сессии» — список (дата, группа/выдержка, профиль, число кадров, время, размер), кнопки «Открыть» (результат открывается без повторного стека; доступны все ползунки проявки/масок и экспорт) и «Удалить». Там же показывается **ориентировочная оценка** времени и кэша по числу кадров/профилю/бэкенду/методу (временный кэш калибровки ~12 МБ/кадр в fast bin2 или ~48 МБ/кадр в standard/max + ~24/97 МБ мастера; калибровочный кэш очищается после сложения). Оценка времени — эвристика (калибровка/регистрация/сложение/проявка с поправками на профиль, CPU и median), точные замеры — в таблицах выше. Проверено на планшете OnePlus Pad 3 (APK): fast 8 лайтов + 3 дарка — 2.5 с, оценка на экране ~2 с / кэш ~156 МБ; сессия сохранена в `filesDir/astro_sessions/s_*` (`master.f32` 24.2 МБ, `master.json`, `session.json`), карточка «Сохранённые сессии» показывает «Сохранено 1 из 3; занято 23 МБ», «Открыть» загружает результат без повторного стека; чипы «Маски и детализация» и «Показать маски» работают, оверлей и легенда отображаются, ползунки открываются.
- **Bayer drizzle (прототип на host-CLI, M5 ред. 12):** `astro-cli stack ... --drizzle --drizzle-pixfrac 0.8` — CPU pull-drizzle в RGB-мастер (scale 1×, квадратный drop, `pixfrac` 0.1–0.95, без отдельной демозаики). Для каждого выходного пикселя и кадра локальный якобиан warp-а даёт положение ближайших R/B/G1/G2-пикселей кадра и точное перекрытие drop-квадрата с пикселем канвы; вклады копятся раздельно по R/G/B с весами, нормируются, «дыры» (вес < 0.01) заполняются диффузией от соседей. Мастер — `master_rgb.f32` (interleaved raw linear RGB, `master_type: "rgb"`, 277 МБ на 24 МП); `develop` автоматически читает RGB-мастер через `developMasterRgb` (WB, DBE по 3 каналам, пересветы, авто-уровни, Asinh/MTF/GHS, маски/финишная обработка, TIFF16/PPM). M31 31 кадр: дыры R/G/B **0.15/0.09/0.16%**, средние веса 4.92/9.85/4.92, drizzle 8.1 с (CPU, 12 потоков), проявка 11.7 с. Сравнение с bicubic-CFA: σ звёзд 2.869 против 2.876 px, bgMAD 4.45 против 5.93, выше локальный контраст галактики; на M31 (PSF ~6 px, scale 1×) выигрыш умеренный, цвет/авто-уровни RGB-мастера требуют доводки; пример — [../docs/screenshots/astro_drizzle_compare.jpg](../docs/screenshots/astro_drizzle_compare.jpg), кроп 1:1 — [../docs/screenshots/astro_drizzle_crop.jpg](../docs/screenshots/astro_drizzle_crop.jpg). Зелёный оттенок в галактике после гамма-хроматического шумодава CFA-ветки устранён: для RGB-мастера добавлен отдельный **линейный хроматический шумодав** (гауссово сглаживание `Cb/Cr` вокруг линейной яркости `Y=0.2126R+0.7152G+0.0722B`, `σ=2.5·chromaDenoise`, яркость сохраняется точно) до нейтрализации/растяжки; гамма-блюр CFA-ветки для RGB-мастера отключён. На M31 диск `[50,50,47]` против CFA `[47,48,46]`, фон `[24,23,26]` против `[23,26,24]`, без зелёного сдвига; обновлены сравнения. Интегрировано в профиль «Максимум»: в CLI `--profile max` включает drizzle по умолчанию (`--drizzle/--drizzle-pixfrac` управляют явно), в Android JNI `profile=max` также использует CPU drizzle для одиночной группы, а в UI профиля «Максимум» появился ползунок `pixfrac` 0.50–0.95 (HDR-группы и fast/standard остаются на CFA-стеке). В приложении RGB-мастер (277 МБ) сохраняется в сессиях (учтено в оценке кэша ~278 МБ; `AstroSessionStore` читает `master_file` из `master.json`), превью и TIFF16 идут через `developMasterRgb`; для превью RGB-мастер предварительно уменьшается box-фильтром до `maxEdge` и проявляется уже уменьшенный мастер (пик памяти ~300 МБ вместо ~1.3 ГБ, превью быстрое), экспорт full-res пока полнокадровый (потоковый RGB-develop — позже; телефон не тестировался). Эксперимент по pixfrac на M31 (31 кадр): 0.65 → средние веса R/G/B 3.25/6.50/3.25, 0.80 → 4.92/9.85/4.92, 0.90 → 6.23/12.46/6.23; дыры во всех случаях ~0.15%, поэтому 0.80 оставлен компромиссом между SNR и drop-shrink. Если дыры покрытия >5% (мало кадров/слабое dithering, напр. 8 лайтов → ~25%), CLI и JNI автоматически откатываются на bicubic CFA-стек. Ограничения: CPU, без sigma-clipping в drizzle, scale 1×, 2×/GPU/потоковый RGB-develop — позже.
- **Осталось из M5:** доводка/интеграция Bayer drizzle в приложение (GPU/Android, max-профиль, sigma-clipping, 2× при необходимости), нейродемозаика, release-сборка (внутренняя готова), тест на телефоне; тонкая доводка проявки — по отдельным референсам.

## Известные ограничения

- Нет RawSpeed (используется LibRaw) и JNI/Android-экрана «Астрофото» — M4.
- GPU-бэкенды поддерживают mean и sigma-clipped mean (не median — для него CPU); full-res GPU-буферы ~528 МБ; нет strip-based GPU-режима и асинхронной загрузки кадров.
- Нет flats/bias в реальных проверках (виньетка/градиент остаются); реального HDR с разными выдержками (M42) в пакете нет — HDR проверен на M31 ISO 25600 + 51200.
- Нет панорам/мозаик (M5–M6), Bayer drizzle, нейродемозаики (M5); flats на реальных данных и M42 HDR по-прежнему не проверены.
- HDR-смешивание — простая линейная эвристика (масштаб exposure×ISO + headroom-веса); тонкая настройка/маски — позже.
- `--pause-ms` — только заготовка для тепловых пауз; интеграция с Android Thermal API и foreground service — M4.
- Регистрация M31: 31/31, poly2 RMS ~0.2 px по не пересвеченным звёздам; нет отбраковки по HFD/эксцентриситету.
