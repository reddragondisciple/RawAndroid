# RAW Converter для Android

Нативное Android-приложение для конвертации и редактирования RAW-файлов зеркальных и беззеркальных камер. Декодирование выполняет **LibRaw 0.22.3** (собран под Android через NDK), обработка — собственный C++-пайплайн, интерфейс — Kotlin + Jetpack Compose (Material 3).

| Главный экран | Редактор | Экспорт | Пакетная обработка |
|---|---|---|---|
| ![Главный экран](docs/screenshots/home.jpg) | ![Редактор](docs/screenshots/editor.jpg) | ![Экспорт](docs/screenshots/export.jpg) | ![Пакетная обработка](docs/screenshots/batch.jpg) |

| Астрофото: настройка | Астрофото: результат |
|---|---|
| ![Астрофото настройка](docs/screenshots/astro_setup.jpg) | ![Астрофото результат](docs/screenshots/astro_result.jpg) |

## Возможности (v0.1 + Астрофото beta M4)

- **Форматы RAW:** CR2, CR3, NEF, ARW, DNG (включая lossy JPEG DNG), RAF (Bayer и X-Trans), ORF, RW2, PEF, SRW и сотни других камер, поддерживаемых LibRaw; плюс TIFF/JPEG-подобные DNG. Ориентация из EXIF/метаданных применяется автоматически.
- **Мгновенный предпросмотр:** пока RAW декодируется, показывается встроенное JPEG-превью кадра со спиннером (особенно заметно помогает на медленных X-Trans RAF).
- **Редактор:**
  - Свет: экспозиция (±4 EV), контраст, света, тени, белые, чёрные;
  - Цвет: температура (2000–12000 K), оттенок, насыщенность, сочность; пресеты баланса белого (Как снято, Авто, Дневной, Облачно, Тень, Лампа накаливания, Люминесцентный);
  - Детали: резкость (unsharp mask), шумоподавление яркости (bilateral), шумоподавление цвета;
  - кнопка **Авто** (авто-баланс белого + авто-экспозиция), **Сброс**;
  - **гистограмма** RGB + яркость в реальном времени;
  - сравнение **До/После** (рендер с настройками по умолчанию);
  - зум пинчем/двойным тапом и панорамирование;
  - диалог информации о файле (камера, объектив, выдержка/ISO/диафрагма/ФР, дата, размер, RAW-кадр).
- **Экспорт:** JPEG (качество 60–100) и HEIF/HEVC (качество 40–100, через `androidx.heifwriter`) в полном разрешении; файлы сохраняются в `Pictures/RAW Converter` через MediaStore — без каких-либо разрешений на хранилище (minSdk 29).
- **Пакетная обработка:** выбор нескольких RAW, предпросмотр любого из них, одни и те же настройки применяются ко всем файлам; формат и качество экспорта общие. Настройки подхватываются из последнего отредактированного фото.
- **Астрофото (бета, M4–M5):** отдельный экран «Астрофото» — выбор RAW через SAF, авто-определение ролей (lights/darks/flats/bias) по EXIF и статистике кадров с ручным циклическим переключением, группы экспозиций и HDR-смешивание нескольких групп, профили «Быстро» (≤15 лайтов, bin 2×, mean, выход 2560 px), «Стандарт» (все кадры, полное разрешение, sigma-clipped mean), «Максимум» (poly2 + Bayer drizzle RGB-мастер, CPU, ползунки pixfrac 0.50–0.95 и sigma-clip κ 0–5, переключатель 1x/2x и GPU (Vulkan) для drizzle; HDR-группы — sigma) и «Ультра» (все лайты + флэты/дарки/биасы, poly3, 3 итерации sigma, Bayer drizzle 2× + sigma-clip; по умолчанию GPU Vulkan, CPU/GLES тоже поддерживают σ-clip; quality gate и веса кадров по inliers/RMS, sigma-clipped мастера калибровки); бэкенды Vulkan Compute / OpenGL ES 3.1 Compute / CPU (median — только CPU, auto-fallback); foreground service с уведомлением и прогрессом по этапам, отменой, wake lock и тепловым предупреждением (PowerManager Thermal API); результат с зумом, гистограммой, WB (нейтральный фон / камерный / без WB), растяжкой Asinh (ползунок K) / MTF (ползунок баланса) / GHS (ползунки D, SP, b) / линейной, удалением градиента DBE, параллельной финишной обработкой (авто-потоки) с видимыми и настраиваемыми локальными масками (чип «Маски и детализация»: резкость/локальный контраст галактики, резкость звёзд, чувствительность маски, шумодав фона/цвета, насыщенность; чип «Показать маски» — оверлей зелёный маска галактики/туманностей, синий маска звёзд; критерии и формулы — в astro/README.md и docs/ASTRO_ROADMAP.md); кнопка «Одиночный кадр» на превью переключает стек на зашитый в RAW JPEG одного из лайтов (кэшируется в сессии, работает после повторного открытия); исправлены цветные ореолы звёзд в «Стандарт»/«Максимум» (потоковые авто-уровни и физический масштаб хроматического шумодава, ред. 20); экспорт JPEG/HEIF/TIFF16 в `Pictures/RAW Converter` (для «Стандарт» — полное 24 МП, для «Быстро» — 2560 px). Проверено на планшете OnePlus Pad 3: M31 8 лайтов + 3 дарка — fast 2.5 с, standard 3.9 с, экспорт JPEG 2560×1710 и 6024×4024, TIFF16 2560×1710 (26 МБ) и 6024×4024 (145 МБ). Движок и CLI: [astro/README.md](astro/README.md), план: [docs/ASTRO_ROADMAP.md](docs/ASTRO_ROADMAP.md).
- **Недавние файлы** (через persistable URI permissions SAF).
- **Локализация:** русский и английский (системный язык), тёмная тема.
- **Открытие «Поделиться/Открыть с помощью»** для RAW MIME-типов.

## Архитектура

```
app/src/main/cpp/
  raw_engine.cpp        JNI-мост: сессии, метаданные, рендер в Bitmap (AndroidBitmap)
  pipeline.cpp/.h       пайплайн постобработки (линейный 16-бит → 8-бит)
  astro_jni.cpp         JNI-мост астро-движка: scan/Run/developToBitmap, прогресс/отмена
  CMakeLists.txt        сборка LibRaw + libjpeg-turbo + libraw_engine.so + libastro_engine.so
app/src/main/java/ru/rawandroid/
  nativebridge/RawNative.kt   JNI-объявления
  nativebridge/AstroNative.kt JNI-объявления астро-движка + AstroCallback
  engine/RawEngine.kt         RawSession (Mutex/ReentrantLock), открытие по fd или ByteArray
  astro/                      AstroModels, AstroController, AstroService, AstroJobStore
  model/                      EditParams, WbPreset, RawMetadata, ExportSettings
  export/ImageExporter.kt     кодирование JPEG/HEIF во временный файл + публикация в MediaStore
  data/                       FileUtils, RecentFilesStore, SettingsStore
  ui/                         RawAppRoot, HomeScreen, EditorScreen, BatchScreen, AstroScreen, контроллеры
  ui/components/              слайдеры, гистограмма, ZoomableImage, панель настроек
  ui/theme/Theme.kt
third_party/
  libraw/               LibRaw 0.22.3 (исходники, LGPL-2.1 / CDDL)
  libjpeg-turbo/        libjpeg-turbo 3.2.2 (исходники, BSD-3-Clause)
tools/host_test.cpp     host-харнесс для проверки пайплайна на десктопе
astro/                  астро-движок (прототип M0–M3: C++17 core + CLI, Vulkan/GLES compute, профили, HDR; см. astro/README.md)
docs/ASTRO_ROADMAP.md   согласованный план астрорежима (v13: M0–M5 частично: GPU/HDR, Android-интеграция, DBE/MTF/GHS, локальные маски, TIFF16, сессии, Bayer drizzle в CLI и «Максимум») 
docs/astro/             диалог-основа, обзор нейродемозаики, инвентаризация тестовых данных, README движка
Samples/                тестовый пакет Samples/AstroPack (31 ГБ, в .gitignore)
```

### Как это работает

1. **Открытие.** Файл читается нативно через `pread` из file descriptor (без копии через Java-heap; для провайдеров без seekable fd — fallback на `ByteArray`). LibRaw делает `open_buffer` + `unpack`. Параллельно `unpack_thumb` достаёт встроенный JPEG для заглушки-превью. Нативное открытие выполняется в `NonCancellable`-блоке, а при отмене корутины (пользователь сразу вышел из редактора) полученный handle гарантированно закрывается — утечек нативной памяти нет.
2. **Полный размер без полного декодирования.** `adjust_sizes_info_only()` даёт точные итоговые размеры и ориентацию; для превью Bayer-RAW декодируется в `half_size` (быстро), X-Trans/линейные DNG — полностью.
3. **Линейный кэш превью.** `dcraw_process()` с камерным WB, sRGB-матрицей, `no_auto_bright`, `highlight=2`, `user_qual=3` (AHD / X-Trans q3) даёт линейный sRGB 16 бит. Ориентированное изображение уменьшается площадным усреднением до 1600 px по длинной стороне и хранится в handle (RGB16, ~10 МБ). LibRaw-объект сразу освобождается.
4. **Базовая яркость.** `computeBaseGain()` (аналог dcraw auto-bright: 1% самых ярких пикселей → белый) считается один раз по превью и используется и для превью, и для полноразмерного экспорта — картинка в редакторе и в файле совпадает по яркости. Там же считаются авто-WB (grey-world по линейным данным) и авто-экспозиция (медиана яркости → 0.18).
5. **Превью-рендер.** По параметрам из `FloatArray(14)` пайплайн работает по полосам (128 строк + гало 4 px для фильтров): WB/экспозиция → мягкое плечо светов → sRGB LUT → шумоподавление (хром: box-blur Cb/Cr; яркость: bilateral 3×3/5×5 по LUT) → тоновая кривая (уровни чёрные/белые, тени/света, S-кривая контраста по яркости с сохранением цветности) → насыщенность/сочность → резкость → RGB888 + гистограмма. Рендер идёт в double-buffer Bitmap (полный 1600 px и быстрый 960 px во время перетаскивания слайдера).
6. **Экспорт.** `nativeRenderFull()` заново декодирует RAW в полном разрешении, рендерит полосами в ARGB_8888 Bitmap, затем `ImageExporter` кодирует JPEG (`Bitmap.compress`) или HEIF (`HeifWriter`, bitmap-режим, тайлы 512×512) во временный файл и публикует его в MediaStore.
7. **Потоки и память.** Все нативные вызовы сериализованы лочью сессии; корутины — `Dispatchers.Default`/`IO`, закрытие сессий вынесено в `RawApp.appScope`. Для полного экспорта пик памяти = LibRaw image + bitmap; для 24 МП это ~330 МБ (включён `largeHeap`), при нехватке памяти пользователь получает сообщение об ошибке.

## Сборка

Требования: JDK 17+, Android SDK с платформой **android-37.1** (`compileSdk = 37`, `compileSdkMinor = 1`), build-tools 37.0.0, NDK **28.2.13676358**, CMake 3.22.1. Gradle wrapper 9.5.0, AGP 9.3.1 (встроенная поддержка Kotlin), Compose BOM 2026.12.00.

```bash
# один раз: установить платформу 37.1, если её нет
~/Android/Sdk/cmdline-tools/latest/bin/android sdk --sdk=$ANDROID_HOME install "platforms;android-37.1"

export ANDROID_HOME=$HOME/Android/Sdk
./gradlew :app:assembleDebug     # отладочная сборка
# APK: app/build/outputs/apk/debug/app-debug.apk (arm64-v8a + x86_64)
./gradlew :app:assembleRelease   # release-сборка (внутренний тест: debug-подпись, если нет keystore.properties)
```

`local.properties` создаётся автоматически (`sdk.dir=...`), в репозиторий не входит. LibRaw и libjpeg-turbo лежат в `third_party/`; libjpeg-turbo собирается через `ExternalProject_Add` (он не поддерживает `add_subdirectory`).

### Тесты

```bash
./gradlew :app:testDebugUnitTest     # JVM-тесты моделей и утилит
```

Host-харнесс для пайплайна (нужен системный LibRaw 0.22.x):

```bash
g++ -O3 -std=c++17 tools/host_test.cpp app/src/main/cpp/pipeline.cpp \
    -Ithird_party/libraw -lraw -o /tmp/host_test
/tmp/host_test photo.cr3 out.ppm preview 1600 0 5500 0 0 0 0 0 0 0 0 0 0 0 2
# аргументы после maxSize: exposure temperature tint contrast highlights shadows whites
# blacks saturation vibrance sharpen nrLuma nrChroma wbMode
# HOST_FLIP=6 /tmp/host_test ... — проверка ориентации (0/3/5/6)
```

## Проверка

Проверено на эмуляторе **Android 17 (API 37.0, x86_64)** и на host-харнессе (LibRaw 0.22.3, 9 образцов с rawsamples.ch, rawpy, canon_cr3):

| Формат | Камера | Размер | Открытие/превью | Экспорт |
|---|---|---|---|---|
| CR3 | Canon EOS M50 | 6024×4020 (24.2 МП) | ✅ | ✅ JPEG (6024×4020), ✅ HEIF (HEVC, 8 бит 4:2:0, декодируется libheif) |
| DNG | Leica M8 | 3920×2638 | ✅ | ✅ пакетно JPEG |
| ORF | Olympus E-3 | 3720×2800 | ✅ | ✅ пакетно JPEG |
| RAF (X-Trans) | Fujifilm X100S | 4934×3296 | ✅ | ✅ пакетно JPEG |
| RW2 | Panasonic DMC-G1 | 4016×3016 | ✅ | — |
| PEF | Pentax K100D Super | 3040×2024 | ✅ | — |
| ARW | Sony DSC-RX10 | 5496×3672 | ✅ | — |
| NEF | Nikon D3S | 4284×2844 | ✅ | — |
| CR2 | Canon EOS 400D (rawpy) | — | образец частично повреждён в источнике | — |

Сценарии на эмуляторе: выбор файла через SAF, редактор (слайдеры, вкладки, пресеты WB, «Авто», «До/После», зум), экспорт JPEG и HEIF (включая авто-переименование `fuji_x100s (1).jpg` при повторном экспорте), пакетная обработка 3 файлов (DNG+ORF+RAF), недавние файлы, русская и английская локализация, обработка ошибки повреждённого файла, отмена открытия на середине декодирования. Тайминги эмулятора: открытие NEF 12 МП — 403 мс, базовый рендер превью 1600 px — 42 мс; с NR 76/65 + резкость 62: быстрый рендер 960 px — 81 мс, полный 1600 px — 153 мс; полный рендер 24 МП (CR3) — 0.4–0.6 с; X-Trans RAF 16 МП открывается на эмуляторе 8–13 с (встроенное JPEG-превью показывается сразу). HEIF-кодирование 24 МП на эмуляторе медленное (программный HEVC, ~25 с) — на устройствах с аппаратным энкодером быстрее.

## Ограничения v0.1

- Экспорт только JPEG/HEIF (8 бит); 16-бит TIFF/PNG/DNG — в планах.
- Нет ручного кропа/поворота, кистей, кривых, пресетов и сохранения истории правок.
- Настройки редактора не сохраняются между запусками (в памяти остаются только для пакетного экрана).
- Очень большие RAW (50+ МП) при экспорте могут не поместиться в память устройства — ошибка обрабатывается и показывается пользователю.
- HEIF требует HEVC-энкодер в системе; при его отсутствии экспорт вернёт ошибку (JPEG продолжит работать).
- LibRaw в текущей сборке слинкован статически. Для публикации в Google Play нужно обеспечить соблюдение LGPL-2.1 (динамическая линковка `.so` LibRaw или предоставление объектных файлов для перелинковки).
- Астрорежим (бета, M4): v1 — дипскай на Bayer-камерах (Sony A7 III; Fuji X-T2/X-Trans отложен), калибровка на CFA, регистрация по звёздам, canvas-first sigma-clipping, профили Быстро/Стандарт/Максимум, GPU Vulkan + OpenGL ES 3.1 Compute с CPU-fallback, HDR по группам экспозиций, отдельный экран «Астрофото», foreground service с уведомлением/отменой/thermal, экспорт JPEG/HEIF, линейный мастер в кэше. Прототип движка и CLI (`astro/`, `astro-cli`) проверены на host, OnePlus 12 и планшете OnePlus Pad 3; Android-приложение с экраном «Астрофото» (M4) собрано и проверено на планшете. План: [docs/ASTRO_ROADMAP.md](docs/ASTRO_ROADMAP.md) (v10); материалы: [docs/astro/](docs/astro/README.md). Ограничения беты: flats не проверены на реальных данных, GPU-медиана не реализована (median — CPU), панорамы/нейросети — следующие этапы (M5–M6); Bayer drizzle завершён (ред. 17–18): host-CLI и профиль «Максимум» приложения (CPU/Vulkan/GLES, sigma-clipping, pixfrac, scale 1x/2x, RGB-мастер 277 МБ / 1.1 ГБ, потоковая RGB-проявка для превью и TIFF16, финишные ядра с масштабом под 2×, strip-тайлинг GPU-drizzle под лимит SSBO 128 МиБ); проверено на OnePlus 12 (Adreno 750) и планшете; DBE, финишная обработка с настраиваемыми масками, GHS, TIFF16, сохранение/список последних 3 сессий и оценка времени/кэша уже в приложении.

## Лицензии

- LibRaw 0.22.3 — LGPL-2.1 / CDDL 1.0 (`third_party/libraw/LICENSE.LGPL`, `LICENSE.CDDL`).
- libjpeg-turbo 3.2.2 — BSD-3-Clause / IJG (`third_party/libjpeg-turbo/LICENSE.md`).
- AndroidX / Jetpack Compose — Apache 2.0.
