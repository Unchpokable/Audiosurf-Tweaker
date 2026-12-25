# Полевой журнал реверса Audiosurf — генерация трассы из аудио и кэш `.ash`

Сессия 2026-12-22. Задача: разобрать, **как игра превращает аудиофайл в трассу** и **что такое
`engine/AudiosurfHC/*.ash`**. Это прямое продолжение `reversing-journal-gameplay.md` §10
(реалтайм-спектр `VisMusic`) и `reversing-journal-render.md` §3 (хребет трассы); здесь — то, что
происходит **до** заезда: предварительный анализ песни, файл-кэш и построение колец.

Правило журнала прежнее: проверенное отделено от предположенного. Если ниже не сказано иное,
утверждение подтверждено декомпиляцией графа CgrPy, дизассемблером/Hex-Rays (IDA Pro 9.3 через
`idalib` MCP) либо воспроизводимой проверкой по корпусу из 592 `.ash`.

---

## Итог одним абзацем

`.ash` — это **не** сохранение, не конфиг и не аудио, а **сырой кэш предварительного анализа песни**:
массив `float32` little-endian без заголовка и метаданных, по одному числу на шаг FFT-блока
(1024 сэмпла исходника). Число `N = floor(SongLength * sourceRate / 1024)` (для 44.1 кГц —
43.0664 значения/с; встречаются также 32/48/88.2/96/192 кГц), имя —
`AudiosurfHC\` + `1` + `SongFileType` + `floor(SongLength*100)` + имя файла песни + `.ash`.
Каждое значение — сумма 12 полос `BASS_GetFFT256`, где полоса есть среднее `sqrt`-нормированных
амплитуд 42 бинов FFT1024 (512 бинов, 43.07 Гц/бин на 44.1 кГц). При первом прохождении песни
`Environment/Highway.cgr` считает этот массив сам (по 500 FFT-шагов за кадр), пишет `.ash` **до**
построения колец, а при повторном запуске читает его вместо анализа. `HighwayFileDo.dll` не хранит
ни `N`, ни максимум, ни его индекс: на загрузке `N` берётся из размера файла, а `maxIntensity` и
`MaxIntensitySampleID` пересчитываются по массиву. Кольца (`Rings:*`), их форма, цвета и трафик
**в `.ash` не входят** — они каждый раз строятся заново: в текущей сборке это делает нативный
канал `tagtracker` (`18616469-…dll`) по массиву интенсивностей, затем `Highway #596` центрирует
трассу и красит кольца, а `StatCollector::Do_ResetStats` генерирует `TrafficPattern`.

---

## 0. Что и какими инструментами установлено

Исследование велось **только статически**, на копии `Audiosurf_Steam/` (Steam Stable; запуск игры
не входил в задачу и не выполнялся). Использованы оба штатных инструмента из
`Docs/AgentWorkflow/reverse-engineering-tools.md`:

* **CgrPy** (`Tools/CgrPy`): `build_proj` → 157 групп, 131 255 каналов, 0 ошибок; `query
  dec/value/parents/writers/find/users/switch`, плюс собственные скрипты поверх
  `cgr.cache.load_project` / `cgr.decomp.Decompiler`. `query switch` **врёт о номерах case'ов**,
  когда в `ChannelSwitch` есть пустые слоты: настоящий индекс — поле `CHRP`; это отдельно
  проверено на `StatCollector #128` (см. §6.3). Для `#934` это меняло картину состояний.
* **IDA Pro 9.3 + `idalib` MCP**: новые базы для `HighwayFileDo.dll`,
  `BASS_PreCalcSong.dll`, `87C266FD-…dll` (`BASS_GetFFT256`), `3B1F74D6-…dll` (`BASS`),
  `BASS_GetLevels.dll`, `18616469-…dll` (`tagtracker`); адреса, дизасм, Hex-Rays, комментарии и
  переименования сохранены в этих `.i64` (в копии игры; чужие старые базы не пересоздавались).
* **Корпус `.ash`**: 592 файла, 32 225 040 байт, проверены все; скрипты и полная таблица —
  в `Temp/trackgen-research/agents/ash-format/` (`ash_format.py`, `corpus_verification.tsv`).
* **Симуляция** `tagtracker` по корпусу — `Temp/trackgen-research/agents/tagtracker/simulate_full.py`
  (rate-зависимые поля передаются из `Temp/trackgen-research/sim_per_rate.py`).

Точные команды и промежуточные выгрузки лежат в `Temp/trackgen-research/` (каталог в `.gitignore`);
ключевые адреса и таблицы продублированы ниже. Ссылки на §10 — это
[reversing-journal-gameplay.md](reversing-journal-gameplay.md).

---

## 1. Общая цепочка «песня → трасса»

```
 FileBrowser::CurrentSongFileName / SongFileType
        │
        ▼
 BASS_PreCalcSong (XX_StartHere #1997)      ← только открывает decode-only поток и возвращает длину
        │  OUT: PrecalcSongLength → VisMusic::SongLength
        ▼
 XX_StartHere::Do_PreCalc (#2013) → Highway::Do_InitHighwayBuilder (#327)
        │  измеряет PreCalc Samples Per Second = 1/(NextTime−StartTime) = sourceRate/1024
        │  считает TotalSampleIterations = floor(rate × PrecalcSongLength)
        │  строит имя .ash и проверяет его наличие (GetFileAttributes → FileSize>0)
        ▼
 Highway::Do_PreBuildEntireHighway (#313), раз в кадр, пока PrecentTrackCompiled<1
        │
 state 0  #935 :  .ash есть  → HighwayFileDo #858/#907 читает массив
        │          .ash нет  → Do_GetSamples #527: BASS_GetFFT256 ×12 полос → сумма → #537[i]
        │                      (≤500 шагов/кадр)
        ▼
 state 1  #936 :  Do_SaveSamplesToFile #861 → HighwayFileDo #862 пишет N float32 в .ash
        ▼
 state 2  #937 :  Do_CountSamples (#1166, считает конечный префикс до NaN)
                  tagtracker #1153  ← нативный генератор колец (Pos/Rot/SongTime/Intensity/…)
                  TrackCompilerState := 6; NumRings := RingIndex+1
        ▼
 state 6  #978 :  #596 центрирует трассу; RingColor/RoadColor по наклону колец
        ▼
 state 7  #979 :  StatCollector::Do_ResetStats → TrafficPattern (блоки на трассе)
        ▼
 state 8  #982 :  PrecentTrackCompiled := 1 → загрузка закончена, заезд
```

Два независимых «подпроцесса» важно не путать:

1. **Предварительный анализ** (этот журнал) — один раз на песню; результат закэширован в `.ash`.
2. **Реалтайм-анализ** (`VisMusic`, §10 прежнего журнала) — каждый кадр во время заезда;
   он использует тот же тип `BASS_GetFFT256` и то же `maxIntensity` как знаменатель громкости,
   но **не** читает `.ash`.

---

## 2. `.ash`: что это и как устроено

### 2.1 Короткая спецификация

```
offset 0                 4*(N−1)      4*N
| float32 LE #0 | ... | float32 LE #N−1 |
```

* **Никакого заголовка, магии, версии, длины, контрольной суммы или хвоста нет.** Файл — ровно
  массив `float32` little-endian; в корпусе все размеры кратны 4 (но загрузчик при остатке 1–3 байта
  просто читает `floor(size/4)` значений, лишнее игнорирует).
* `N = floor(fileSize / 4)` — на загрузке **`#319 TotalSampleIterations` перезаписывается из длины
  файла**, а не наоборот.
* `N = FLOOR(SongLength × sourceRate / 1024)`, где `SongLength` — реальная длительность
  (`PrecalcSongLength`), а `sourceRate` — частота дискретизации исходника (не 44100 константа!).
  В корпусе: 44100 (528 файлов), 48000 (32), 88200 (12), 192000 (11), 96000 (8), 32000 (1).
  Это ровно `PreCalcSamplesPerSecond = sourceRate/1024`, измеренная игрой (§3.3); шаг — один
  FFT-блок из 1024 сэмплов.
* Один элемент — **`Intensity Sum`**: сумма 12 полос `BASS_GetFFT256` (`Σ max(0,band)`, полосы >5
  пропускаются), **сырая, не нормализованная** (в корпусе 0.0…2.0329, среднее ≈0.55). Это не
  громкость в дБ, не спектр и не время.
* Ни `maxIntensity`, ни `MaxIntensitySampleID` в файле **не хранятся**: оба пересчитываются
  `HighwayFileDo` при загрузке. `Average Intensity` тоже не хранится и пересчитывается графом
  (`CalcAverage #1203`). Не хранятся и все `Rings:*`, цвета, `NumRings`, `SecondsPerSample`,
  `AdjustedSpeed` — они строятся заново из массива.
* Метаданные проверены и эмпирически: `int32/float32(N)` и `int32/float32(argmax)` не встречаются
  ни в одном из 592 файлов; `N` попадает в формулу из имени для всех 592; места под заголовок в
  размере нет.

### 2.2 Имя файла — это и есть ключ кэша

В `Highway #830 Do_DetermineHighwayFileName` → `#845 Set Text` путь собирается так:

```
<installPath_EscapedBackslashes> + "AudiosurfHC\\"
+ ValueToText(HighwayCreationVersion #843 = 1)
+ ValueToText(VisMusic::SongFileType #13)
+ ValueToText(FLOOR(StartGroup::OUT: PrecalcSongLength #316 * 100))
+ FileBrowser::CurrentSongFileName          (с расширением!)
+ ".ash"
```

Итог для обычной песни: **`11` + `floor(длительность*100)` + `имя_файла_с_расширением` + `.ash`**.
Пример: `111447009. Memories Of Innocence.mp3.ash` = версия `1`, тип `1`, длительность `14470`
(144.70 с), имя `09. Memories Of Innocence.mp3` + `.ash`. Все 592 файла корпуса начинаются с `11`.

* `HighwayCreationVersion = 1` — константа без писателя. Смена версии инвалидирует весь кэш.
* `SongFileType` по коду `VisMusic #29 Do_SeeIfItIsWMA`: `.OGG/.FLAC/.WAV` → 1, `.WMA` → 0,
  `.MP3` → 0 (либо 2, если разрешён iTunes-путь), `.M4A` → 2, `.M4P` → 3; **но конец того же
  действия безусловно ставит `SongFileType := 1`**. В корпусе все 592 — с типом 1. Для файлов
  с ведущими цифрами в имени (например `09. …`) граница цифр длительности неоднозначна сама по
  себе; её однозначно разрешает модель `N = floor(L*rate/1024)` (§2.5).
* `HighwayFiles Cache Path #846` (`c:\AudiosurfHC\`) — **мёртвая строка** без читателей и писателей;
  не использовать. Реальный префикс — `StartGroup::installPath_EscapedBackslashes +
  "AudiosurfHC\\"`: `Install Path` = текущий рабочий каталог игры + `\` (выставляется
  `XX_StartHere::Do_DiscoverWorkingDirectory`), обратные слэши удвоены (Win32 их схлопывает).
  В нашей копии фактический кэш лежит в `Audiosurf_Steam/engine/AudiosurfHC/` — значит, рабочий
  каталог игры — `engine/`. В строке пути слэши двойные (`…\AudiosurfHC\\11…ash`), это нормально.
* Особые ветки: **туториал** — `1tutorial<LadderLevelBeingPlayedRightNow>.ash`;
  **CD** — `1<CDDB_Current><Play_Track>.ash`; **радио** — путь считается как обычный, но
  `HighwayFileAlreadyExisted?` принудительно = 1, и читается BufferVault `#907`/`#908`
  (в стоковом графе он пуст — ветка, похоже, нерабочая). В корпусе нет ни одного tutorial/CD-файла.
* Имя песни входит в ключ, поэтому **переименование файла или смена длительности на ≥0.01 с**
  (меняет `floor(len*100)`) дают промах кэша; перезапись содержимого с тем же именем — нет.
  Это же объясняет префикс `112504…` у `Delain - April Rain (1).mp3.ash`: 25.04 с при 48 кГц.

### 2.3 `HighwayFileDo.dll` — чтение и запись

`Aco_HighwayFileDo::CallChannel` — `0x10001750` (размер `0x51b`), конструктор `0x10001180`.
9 дочерних каналов (порты `GetChild(i)`, порядок конструктора):

| i | имя в конструкторе | назначение |
|---:|---|---|
| 0 | `File Path` | путь (Text, читается как WString через vtable+0x60) |
| 1 | `Load? (0 to save)` | `>0` → загрузка; `<=0` или NaN → запись |
| 2 | `Sample Array size` | на загрузке **OUT** = N; на записи **IN** = n |
| 3 | `Sample Array index` | сквозной индекс, который выставляет `CallChannel` |
| 4 | `Sample Array` | значение по текущему индексу (`Set/GetFloat`) |
| 5 | `Max Intensity` | на загрузке **OUT** = максимум; при записи не трогается |
| 6 | `Max Intensity sampleid` | на загрузке **OUT** = индекс максимума |
| 7 | `BufferVault` | опциональный источник при загрузке; запись в него не реализована |
| 8 | `DeleteFile?` | `>0` + непустой путь → `DeleteFileW(path)`, затем выход |

Фактическая проводка в `Environment/Highway.cgr`:

| порт | `#858` load file | `#862` save | `#907` load vault |
|---:|---|---|---|
| 0 | `#838 HighwayFile_FullPath` | `#838` | `#838` |
| 1 | `#859` = **1** | `#860` = **0** | `#859` = 1 |
| 2 | `#319 TotalSampleIterations` | `#319` | `#319` |
| 3 | `#538 Index_Samples` | `#538` | `#538` |
| 4 | `#537 RingSamples: SampleIntensity` | `#537` | `#537` |
| 5 | `#528 maxIntensity` | `#528` | `#528` |
| 6 | `#588 MaxIntensitySampleID` | `#588` | `#588` |
| 7 | — | — | `#908 BufferVault` |

Точный псевдокод (из дизасма; проверено Hex-Rays):

```c
// DELETE
if (child8 && child8->GetFloat() > 0.0 && child0) {
    DeleteFileW(child0->GetWString());            // ошибки → ShowDebugMessage по GetLastError (2/5/иное)
    return;
}
if (!(child1 && child2 && child3 && child4 && child5 && child6)) return;

if (!(child1->GetFloat() > 0.0)) {                // SAVE
    if (child7) { ShowDebugMessage("tried to save to BufferVault. No action defined."); return; }
    h = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_WRITE, NULL, CREATE_ALWAYS, NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    n = (int)(double)child2->GetFloat();          // __ftol2, trunc toward zero
    float *buf = new float[n];
    for (i = 0; i < n; ++i) { child3->SetFloat(i); buf[i] = child4->GetFloat(); }
    WriteFile(h, buf, 4*n, &written, NULL);       // результат не проверяется
    CloseHandle(h);
    return;
}

// LOAD — файл
h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, NORMAL, NULL);
if (h == INVALID_HANDLE_VALUE) return;            // молча
DWORD sz = GetFileSize(h, NULL);
int n = sz >> 2;                                  // floor(байты/4)
ReadFile(h, buf, 4*n, &read, NULL);               // результат и read не проверяются
child2->SetFloat((float)n);                       // #319 := N из длины файла
float m = 0.0; int mi = 0;
for (i = 0; i < n; ++i) {
    child3->SetFloat((float)i);
    child4->SetFloat(buf[i]);
    if (buf[i] > m) { m = buf[i]; mi = i; }       // строгое >; NaN не обновляет; равенство → первый
}
child5->SetFloat(m);                              // #528 maxIntensity
child6->SetFloat((float)mi);                      // #588 MaxIntensitySampleID
```

Ключевые последствия:

* **При загрузке `#319 := floor(fileSize/4)`**; `maxIntensity` и `MaxIntensitySampleID`
  пересчитываются по **всему** массиву от `m=0.0, mi=0`. При свежем расчёте максимум ищется только
  по `5 < i < N−5` (т.е. `i ∈ [6, N−6]`, `#555`); на загрузке — по всем `N`. Если максимум попал бы
  в первые 6/последние 5 значений, значения разошлись бы; в корпусе такого нет ни в одном из 592
  файлов (`argmax` вдали от краёв).
* **`maxIntensity` и `MaxIntensitySampleID` в файл не пишутся** (на записи порты 5/6 не читаются).
* **Не атомарно**: `CREATE_ALWAYS` + один `WriteFile` на месте, без temp/rename/`FlushFileBuffers`.
  При обрыве остаётся частичный (или пустой) файл; при следующем запуске непустой частичный файл
  будет принят как валидный. Ошибки чтения/записи нигде не диагностируются.
* **`Load?` NaN** трактуется как запись (`fcomp 0.0; test ah,41h` → jnz на save).
* **`Load?`/`DeleteFile?`** — float-каналы; на записи `n = trunc(float)`, отрицательное/0/NaN
  дают пустой файл (`new[0]`), без валидации.
* **NaN проходит насквозь**: загрузка вызывает `SetFloat` для каждого элемента (включая NaN),
  запись читает `GetFloat` и пишет сырые биты; максимум-скан NaN игнорирует. Лишний остаток
  1–3 байта не читается.
* BufferVault-ветка (`#907`): `GetDataSize()` → `n = bytes>>2`, `GetData()` → `float*`,
  те же `#319/#537/#528/#588`; сохранять в vault нельзя (debug-сообщение). В стоковом
  `Highway.cgr` `#908` не имеет ни `BUFV`/`BUFS`, ни писателей — см. §8.
* Удаление (`DeleteFile?`) используется только `SongSelector/RadioBrowser.cgr #553/#1000` для
  чистки радио-кэша; к обычному `.ash` отношения не имеет.

### 2.4 Когда `.ash` читается и когда пишется

* **Проверка наличия** — `#851 GetFileAttributes` (открывает путь, `OUT:FileSize #852 :=
  GetFileSize` или 0); `#854` — `FileSize > 0`; `#850 HighwayFileAlreadyExisted? := 1/0`.
  **Единственный критерий валидности кэша — «файл существует и его размер > 0».** Ни магии,
  ни чётности, ни контрольной суммы, ни времени/даты, ни сверки длины с длительностью нет.
  Любой непустой файл с правильным именем будет прочитан; `N` станет его длиной/4.
* **Промах кэша**: state 0 `#935` → `#841` (нет файла) → `#877` (`UseQuickTimeFFT?`; по умолчанию 0)
  → `#527 Do_GetSamples`: за кадр не более `MaxSamplesPerFrame = 500` итераций; заполняет
  `#537[0..N−1]`, обновляет `maxIntensity`/`MaxIntensitySampleID`/`Average Intensity`,
  `CurrentSampleIteration++`. Когда `CurrentSampleIteration >= TotalSampleIterations` →
  `#955 TrackCompilerState := 1`.
* **Запись**: state 1 `#936` = `#861 Do_SaveSamplesToFile` → `#862 HighwayFileDo` (`Load? = 0`) →
  `#955` → state 2. То есть сохраняется **сырой массив `#537` после FFT-счёта, но до построения
  колец**. Если файл уже существовал, state 1 **не посещается** и `.ash` не перезаписывается.
* **Попадание в кэш**: state 0 → `#841` → `#857 Do_LoadSamplesFromFile` → (радио — `#907`, иначе
  `#858`) → `TrackCompilerState := 2` (+ `CalcAverage`: `Average Intensity := Σ#537[0..N−1] / N`).
  State 1 пропускается; прогресс-бар прыгает `0 → 0.6 → 0.93 → 0.99 → 1`.
* QuickTime-ветка (`#877/#885`) включается `StartGroup::UseQuickTimeFFT?` — у флага нет
  писателя, значение по умолчанию 0, т.е. в текущем графе ветка мертва. Если бы её включили,
  она сохраняла бы тот же массив через `#862` при `precalcQuickTimeFFTMode > 2.5`; вживую
  не проверялась.

### 2.5 Корпус: 592 файла, полная проверка

Все 592 файла в `Audiosurf_Steam/engine/AudiosurfHC/` разобраны скриптом
`Temp/trackgen-research/agents/ash-format/corpus_report.py`.

| свойство | значение |
|---|---:|
| файлов / байт | 592 / 32 225 040 |
| размер, байт | 4 692 … 307 952 |
| N = size/4 | 1 173 … 76 988 |
| `size % 4` | 0 у всех 592 |
| версия / SongFileType в имени | 1 / 1 у всех 592 |
| всего float | 8 056 260 |
| NaN | 7 463, только в 2 файлах, все биты `0xFFFFFFFF` |
| отрицательные | 0 |
| нулей | 19 219 (0.24 %) |
| min / max | 0.0 / 2.03290105 |
| медиана | 0.5704 у 590 полностью чистых файлов (0.5706 по всем конечным значениям) |

**Проверка формулы `N = floor(L * rate / 1024)`.** Для каждого файла перебраны все разбиения
имени `1|1|<цифры>|<имя>.ash` и все правдоподобные `rate` из
`{44100,48000,32000,22050,11025,96000,88200,192000,8000,16000}`. Условие:
`floor(d/100 * rate/1024) <= N <= floor((d+1)/100 * rate/1024)`, где `d = int(цифры)` — т.е.
существует `L ∈ [d/100, (d+1)/100)`, для которого `N = floor(L*rate/1024)`.
**Файлов без объяснения — 0; ровно один согласованный `(rate, split)` на каждый файл.**
Наивные варианты «floor/round/ceil по округлённому префиксу» дают 460/401/129 совпадений из 592 —
то есть игра использует **реальную** (не округлённую до сотых) длительность.
`E = N − floor(d/100*rate/1024)` принимает 0 (460 файлов), 1 (127), 2 (5) — это и есть вклад
реальной доли секунды.

Примеры:

| файл | N | rate | d/100 | floor(d·sps) | E | max @ argmax |
|---|---:|---:|---:|---:|---:|---|
| `111447009. Memories Of Innocence.mp3.ash` | 6231 | 44100 | 144.70 | 6231 | 0 | 1.03870666 @ 5636 |
| `112504Delain - April Rain (1).mp3.ash` | 1173 | 48000 | 25.04 | 1173 | 0 | 0.716975391 @ 918 |
| `1117445New Years Day - I Still Believe.mp3.ash` | 7513 | 44100 | 174.45 | 7512 | 1 | 1.14694428 @ 3304 |
| `1123001(03) [Within Temptation] And We Run.flac.ash` | 43128 | 192000 | 230.01 | 43126 | 2 | 0.36486575 @ 27299 |
| `113460101 Infected Monarchy.flac.ash` | 14901 | 44100 | 346.01 | 14901 | 0 | 1.01146197 @ 5438 (NaN-хвост) |
| `1143936Rachael Starr - Till There Was You…mp3.ash` | 18921 | 44100 | 439.36 | 18921 | 0 | 0.999736309 @ 16558 (2 NaN) |

Частоты по расширениям (частота исходника не выводится из расширения — бывают FLAC 44.1/48/88.2/96/192
и MP3 32/44.1/48):

| rate | всего | .flac | .mp3 | .m4a | .ogg |
|---:|---:|---:|---:|---:|---:|
| 44100 | 528 | 246 | 257 | 24 | 1 |
| 48000 | 32 | 16 | 16 | 0 | 0 |
| 88200 | 12 | 12 | 0 | 0 | 0 |
| 192000 | 11 | 11 | 0 | 0 | 0 |
| 96000 | 8 | 8 | 0 | 0 | 0 |
| 32000 | 1 | 0 | 1 | 0 | 0 |

### 2.6 NaN-хвосты и нули

Два файла имеют **NaN в хвосте** (биты `0xFFFFFFFF`, тихий отрицательный NaN):

| файл | N | первый NaN | NaNs | rate / длительность |
|---|---:|---:|---:|---|
| `113460101 Infected Monarchy.flac.ash` | 14901 | 7440 | 7461 до конца | 44100 / 346.01 с |
| `1143936Rachael Starr - Till There Was You (Gabriel & Dresden Club Mix).mp3.ash` | 18921 | 18919 | 2 до конца | 44100 / 439.36 с |

`N` у обоих соответствует формуле — это не паддинг. `HighwayFileDo` на загрузке **не режет** NaN:
`#319 = N` (14901/18921), `#537` получает NaN как есть, max/argmax считаются по конечным значениям.
Защита от NaN живёт в графе: `#1166 Do_CountSamples` идёт по `#537` и при первом значении, чей
`Value to Text` содержит `'#'`, прекращает счёт (текстовое представление NaN в игре содержит `#`);
`SampleCount #1168` = длина **конечного префикса** до первого NaN: **7440** и **18919**.
`tagtracker` получает и `SampleCount`, и полный массив. `#1122–#1125` — ещё одна такая проверка
в мёртвой ветке. Происхождение этих двух хвостов не доказано (возможно, сбой/обрыв при FFT или
старая версия); важно, что формат они не нарушают и игра их читает по описанной семантике.
Оговорка: кольца/SampleCount используют только конечный префикс, но `CalcAverage #1203` на
загрузке всё равно суммирует весь N и даёт `Average Intensity = NaN` для этих двух файлов (§3.4).

**Нулевые хвосты** есть у 201 файла (1…262 нуля; ≈до 6 с), ведущие нули — у 169, самый длинный
внутренний zero-run — 8403 сэмпла. Это реальные нулевые `Intensity Sum` (тишина/пауза), а не
padding: никакого выравнивания в коде нет, `N` ровно по формуле.

### 2.7 Что с `.ash` можно делать снаружи

* **Читать**: `float32 LE`, `N = size//4`; `maxIntensity/argmax` — по всем N строгим `>` от 0.0.
  Для свежего расчёта максимум брался по `[6, N−6]`, но в корпусе он всегда внутри.
* **Писать**: достаточно положить `<install>/engine/AudiosurfHC/` файл с правильным именем и
  массивом из `N = floor(L*rate/1024)` float'ов. Игра проверит только существование и размер>0,
  подставит `N` из длины и построит кольца из этих значений. Это готовый путь к **программной
  генерации/подмене трассы** без изменения аудио и без перехвата FFT.
* **Не пытаться** положить в `.ash` кольца, цвета, `TrafficPattern`, `maxIntensity` или `N`:
  их там нет и они будут проигнорированы/пересчитаны. Для подмены трассы менять надо сам массив
  интенсивностей (или уже готовые каналы в памяти, если нужен точечный эффект).
* **Осторожно с именем**: длительность в имени — `floor(PrecalcSongLength*100)`; при
  `N = floor(L*rate/1024)` реальная длина восстанавливается лишь с точностью до интервала
  `[d/100,(d+1)/100)`. Для 44.1к ширина интервала по N — 0–1 значение; 2 встречается только
  у 11 файлов 192 кГц. Для точного совпадения имени берите `L` из фактической длительности BASS.
* **Удалять** `.ash` безопасно: `engine/AudiosurfHC/ashfiles.txt` прямо говорит:
  «Audiosurf uses ASH files to speed up loading of songs it has already processed once. Removing
  them will not cause problems.» (сам файл ниоткуда в коде не читается — это записка разработчика).
  Удаление означает лишь повторный FFT-скан при следующем запуске.

---

## 3. Как из аудио получается `SampleIntensity`

### 3.1 `BASS_PreCalcSong` ничего не сканирует

`Aco_BASS_PreCalcSong::CallChannel` (`BASS_PreCalcSong.dll` @ `0x10001170`) — тонкая обёртка.
Порты: 0 `BASS` (интерфейс ядра), 1 `Source` (0=file, 1=CD, 2=buffer), 2 `Drive`, 3 `Track`,
4 `Text File Path`, 5 `Type`, 6 `OUT: Song Length`. Она вызывает `Aco_BASS::PreCalcSong` (ядро
`3B1F74D6-…dll` @ `0x10001320`; vtable `+0xB0`), который:

* `Source <= 0` → `PlayFile(path, type, decodeOnly=1)`;
* `Source == 1` → `PlayCD(...)`;
* `Source > 1` → buffer (через канал недостижимо: `CallChannel` отображает `≤0→0`, иначе `→1`).

Поток создаётся **decode-only** (`BASS_StreamCreateFile`, флаги `0x80200000` =
`BASS_UNICODE | BASS_STREAM_DECODE`) — его не проигрывают и никакие FFT не считают. Возврат —
`BASS_ChannelBytes2Seconds(BASS_ChannelGetLength(stream))` (для CD — длина трека). Это значение
пишется в порт 6 `OUT: Song Length`. **Живой экземпляр — `XX_StartHere #1997`** (через
`Do_InitPreCalc #1989`), вызывается один раз при выборе песни и кладёт результат в
`StartGroup::OUT: PrecalcSongLength #1999` → `VisMusic::SongLength`. Копии `VisMusic #209/#204/#211`
— сироты; в частности `VisMusic::Do_PreCalcSong` не вызывается.

### 3.2 `BASS_GetFFT256` — на самом деле FFT1024, 512 бинов, 12 полос

Имя типа обманчиво дважды. `Aco_BASS_GetFFT256::CallChannel` (DLL `87C266FD-…`, `0x10001900`)
зовёт у `BASS` слот `+0x98` (`GetSpectrumFFT512`, `0x10002260`), который вызывает
`BASS_ChannelGetData(stream, buf, 0x80000002)` = **`BASS_DATA_FFT1024`**. Это **1024-точечный FFT**
(окно Ханна, все каналы сведены в моно) → **512 magnitude-бинов**, шаг `sourceRate/1024`:
43.0664 Гц на 44.1 кГц (46.875 на 48 кГц).

Порты канала (по конструктору): 0 `BASS`, 1 `Sample Count` (число полос; в игре `12`),
2 `NormalizeMode` (в игре `1` = `VisMusic::NormalizationMode_Main12`), 3 `OUT: Array Index`,
4 `OUT: Array` (`RingsHelper: Spectrum`), 5–8 — второй выход («256 бинов») **мёртв**.

Алгоритм ровно такой:

1. Взять 512 magnitude-бинов `v[0..511]` (BASS возвращает 0..1 для 16-bit входа).
2. Нормализация mode 1 применяется к `i=1..511`: **`v ← sqrt(v)`** (режимы 0/2/3/4 — тождество,
   `sqrt(sqrt)`, корень 8-й степени, логарифм; игра использует 1).
3. `j = int(512/12) = 42`. Для полосы `k = 0..11`: **`band[k] = mean(v[1+42k .. 42+42k])`**
   (42 бина; `v[1..504]`). Бины `0` и `505..511` не используются.
4. `OUT: Array Index := k`, `OUT: Array := band[k]` для каждого k.

Итоговая геометрия полос (44.1 кГц): полоса 0 = бины 1…42 = 43.1…1808.8 Гц; полоса 1 =
1851.9…3617.6 Гц; …; полоса 11 = 19939.8…21705.5 Гц. Ширина 42×43.0664 = **1808.79 Гц**.
Это в точности совпадает с измеренными в §10.8 границами; **поправка к §10.8**: там модель
описана как «256 бинов по 86.13 Гц, 21 бин на полосу». Эквивалентная ширина полосы та же, но
реальный FFT — 1024-точечный (512 бинов по 43.0664 Гц, 42 бина на полосу), а «256-биновый»
второй выход вообще не пишется.

**Почему `SpectrumHit256` всегда ноль (закрывает §10.9).** `CallChannel` вызывает
`GetChild(5..8)` и **выбрасывает указатели**: читаются только дети 0–4. Порты 5–8 не пишутся
никогда. Это не ошибка чтения/проводки и не особенность `MinimalDetail?` — мёртвый выход в самом
коде DLL.

### 3.3 Измерение `PreCalc Samples Per Second`

При инициализации (`Do_InitHighwayBuilder #327` → `Do_CalcSamplesPerSecond #737`):

```
BASS_SetPosition(0)
StartTime := BASS_GetSongPosition()
BASS_GetFFT256(...)                  // один шаг FFT1024; на decode-потоке он потребляет 1024 сэмпла
NextTime  := BASS_GetSongPosition()
BASS_SetPosition(0)
PreCalcSamplesPerSecond #383 := 1/(NextTime − StartTime)
```

`BASS_GetSongPosition` возвращает секунды; разница — `1024/sourceRate`, значит
`PreCalcSamplesPerSecond = sourceRate/1024`:
**43.06640625** для 44.1 кГц, **46.875** для 48 кГц (в снимке `#383=43.0664`,
`BASS_GetSongPosition=0.0232199542 = 1024/44100`). Это **измерение**, а не константа; decode-поток
BASS идёт на частоте исходника, а не на частоте устройства (`BASS_Init(1, 44100, …)`).

Отсюда:

* `TotalSampleIterations #319 := FLOOR(PreCalcSamplesPerSecond #383 × StartGroup::OUT:
  PrecalcSongLength #316)`;
* `SecondsPerSample #1156 := 1/#383` (=0.02322 с на 44.1к);
* `AdjustedSpeed #381 := Player::PlayerSpeedScaler(3.25) × 25 / #383` (=1.88662 на 44.1к) —
  передаётся в `tagtracker` (порт 3) как множитель темпа набора колец;
* имя `.ash` получает `FLOOR(PrecalcSongLength*100)` — реальную длину, а не округлённую.

### 3.4 `Do_GetSamples`: один шаг — один FFT-хоп

`#527 Do_GetSamples` (state 0, промах кэша) за кадр делает не более `MaxSamplesPerFrame = 500`
итераций, пока `CurrentSampleIteration < TotalSampleIterations`:

```
LoopsThisFrame := MIN(TotalSampleIterations − CurrentSampleIteration, 500)
for CurrentLoop in 0..LoopsThisFrame:
    BASS_GetFFT256 #366  →  RingsHelper:Spectrum #369[0..11]     (12 полос, режим 1)
    Do_Normal #804:
        IntensitySum #373 := 0
        for b in 0..SampleCount(12):
            RingsHelper:Spectrum[b] := MAX(0, Spectrum[b])
            если Spectrum[b] > 5: IntensitySum не меняется     // «выброс» пропускается, не клипуется
            иначе: IntensitySum += Spectrum[b]
    Do_CodifyResults #530:
        Average Intensity #508 += IntensitySum / TotalSampleIterations
        if CurrentSampleIteration > 5 && CurrentSampleIteration < TotalSampleIterations − 5:
            if IntensitySum > maxIntensity:                    // строго >
                maxIntensity #528 := IntensitySum
                MaxIntensitySampleID #588 := CurrentSampleIteration
        Index_Samples #538 := CurrentSampleIteration
        RingSamples.SampleIntensity #537[Index_Samples] := IntensitySum
        CurrentSampleIteration++
if CurrentSampleIteration >= TotalSampleIterations: TrackCompilerState := 1
```

* `SampleIntensity[i]` — **сумма 12 полос** (после `max(0,·)`, с пропуском полос >5), **без
  деления на `maxIntensity` и без иных масштабов**. Именно она уходит в `.ash`.
* `maxIntensity` (свежий расчёт) — максимум той же суммы на `i ∈ [6, N−6]`; `MaxIntensitySampleID`
  — его индекс; `Average Intensity` — среднее по всем N.
  *(В state 2 `tagtracker` затем перезаписывает `maxIntensity` на свой `baseline` — см. §4.3:
  для обычных песен это raw max после клампа `[0,10]`, без краевых исключений.)*
* Условие `>5` практически не срабатывает: `band` — среднее `sqrt(magnitude)`, т.е. 0…1;
  максимальная сумма в корпусе 2.03 (порог 5 недостижим на нормальном материале).
* `#485` сбрасывает `maxIntensity := 0` (а также `Average Intensity` и др.), но
  **`MaxIntensitySampleID` отдельно не обнуляется**: его единственный писатель — `#589` при
  `IntensitySum > maxIntensity`. При равенстве максимумов остаётся первый индекс.
* На каждый шаг тратится один `BASS_ChannelGetData(BASS_DATA_FFT1024)` — он декодирует и
  **съедает 1024 сэмпла**, т.е. шаги идут подряд без пропусков от начала трека (после измерения
  rate позиция возвращена в 0). Поэтому `SampleIntensity[i]` соответствует окну, начинающемуся
  примерно на `i*1024/sourceRate` секунд. Точное поведение на хвосте (неполный последний блок)
  не проверялось (возврат BASS не проверяется).
* На загрузке из `.ash` этот цикл не выполняется; `maxIntensity`/`MaxIntensitySampleID`
  приходят из `HighwayFileDo`, а `Average Intensity` считается `CalcAverage #1203` как
  `Σ #537[0..N−1] / N` (при NaN в хвосте — NaN). В Highway это значение больше не читается;
  его импортируют `TrafficCommander` и `SetPiecesBlack2`, а что именно они с ним делают — не
  трассировалось (см. §8).

### 3.5 `BASS_GetLevels` и `SongLevel` — легаси, не используются

`BASS_GetLevels.dll` возвращает вектор `(L,R,max)` из `BASS_ChannelGetLevel` (low16 = левый,
high16 = правый, 0…32768). Все его потребители в графе **недостижимы**: `Do_LevelMethod #827`,
`Do_GetLevel #516`, `Do_SingleBin #805`, `Do_CompositeSpectrumData #365`, `Do_GetHitsByFrequencyGroup
#751`, `Do_LEVEL_TotalSpectrumHit #200`; `SongLevel #825` и `MaxSongLevel #524=32768` не имеют
живых читателей. Живой `Do_GetBassLevels #826` (имя обманчиво) на самом деле идёт в
`DoFFT_Method #829 → #366 BASS_GetFFT256 → #804 Do_Normal`. Никакого `BASS_ChannelGetLevel` в
предварительном анализе нет.

### 3.6 Поправки к `reversing-journal-gameplay.md` §10

1. **§10.9**: `SpectrumHit256` всегда ноль потому, что `BASS_GetFFT256` выбрасывает детей 5–8, а не
   потому, что «порты не разведены» или «режим». Вопрос закрыт.
2. **§10.8**: измеренные полосы и границы верны, но описание «256 бинов по 86.13 Гц, 21 бин на
   полосу» — эквивалентная переформулировка. На деле: `BASS_DATA_FFT1024` → 512 бинов по
   43.0664 Гц; 42 бина на полосу; бины 0 и 505–511 не используются; нормализация mode 1 — `sqrt`.
3. **§10.2**: `TotalSpectrumHitThisFrame := MIN(1, sum / maxIntensity)` — верно; `maxIntensity`
   вычисляется в этом же предварительном проходе (свежий максимум по `[6,N−6]`, при загрузке
   `.ash` — по всем N; затем его перезаписывает `tagtracker` на `baseline`, §4.3).
4. Живой `Do_GetBassLevels` — это не `BASS_GetLevels`; уровень песни (`SongLevel`) в текущей
   сборке мёртв и для генерации трассы не используется.

---

## 4. Из `SampleIntensity` в кольца: нативный `tagtracker`

### 4.1 Почему это не `Highway.cgr`

В графе `Highway` есть старые `Do_ShapeRingPath #418`, `Do_FindLocalMaxima #958`,
`Do_CreateRings #534`, `Do_StoreSampleData #670` и т.п. — но при `newmode? #1151 = 1`
(константа без писателя) **все они недостижимы**. State 2 (`#937 Do_CreateRings`) в живой ветке
делает только:

```
Do_CountSamples #1166  → SampleCount #1168 = длина конечного префикса до первого NaN
SecondsPerSample #1156 := 1 / PreCalcSamplesPerSecond
tagtracker #1153       → нативный генератор ВСЕХ колец
TrackCompilerState := 6
NumRings #65 := RingIndex #193 + 1
LocalMaximaPercentage #583 := LocalMaximaCount #564 / NumRings
```

`tagtracker` — тип канала с GUID `18616469-E3A9-4AD7-AF1B-C3FABC25E831.dll` (51 200 Б, тип
`tagtracker`, класс `tagtracker`, `CallChannel` тело `0x10002790`, конструктор `0x100015b0`).
Он вызывается один раз, синхронно, из `#937`. У него **31 обязательный дочерний порт**
(конструктор задаёт ровно 31 тип; все указатели проверяются на NULL, при любом NULL —
тихий `return`). Он заменяет и старую геометрию (`Pos/Rot`), и старый поиск максимумов.
`LocalMaximaPercentage #583` при этом читается снаружи (`Stage/XX_Camera.cgr #328`);
`MaximumMaximaSignificance #722` имеет 7 внешних импортёров, `BiggestRing #593` —
`TrafficCommander`.

### 4.2 Порты `tagtracker #1153`

| порт | канал Highway | роль |
|---:|---|---|
| 0 | `#1168 SampleCount` | IN: длина конечного префикса (после NaN-отсечки) |
| 1 | `#538 Index_Samples` | OUT-курсор: выставляется `i` на каждом сэмпле (остаётся N−1) |
| 2 | `#537 RingSamples: SampleIntensity` | IN: массив интенсивностей |
| 3 | `#381 AdjustedSpeed` | IN: 1.88662 (`PlayerSpeedScaler 3.25 × 25 / 43.0664`) |
| 4 | `#501 MinVisSpeed` | IN: 0.1 (нижний порог нормализации) |
| 5 | `#1156 SecondsPerSample` | IN: 0.02321995 |
| 6 | `#1149 A\|\|B` | IN: `Sidewinder? \|\| ForceSidewinder?` → roll 1.57 |
| 7 | `#193 RingIndex` | OUT-курсор строк; после цикла = N−1 |
| 8 | `#182 Rings: Pos` | OUT: Array Vector |
| 9 | `#183 Rings: Rot` | OUT: Array Vector `(pan, tilt, roll)` |
| 10 | `#320 Rings: SongTime` | OUT |
| 11 | `#341 Rings: Intensity` | OUT (нормированная, 0.1…1) |
| 12 | `#644 Rings: LocalMaxima?` | OUT: significance |
| 13 | `#564 LocalMaximaCount` | OUT |
| 14 | `#722 MaximumMaximaSignificance` | OUT |
| 15–22 | `#469/#470/#505/#506/#598/#599/#600/#601` | OUT: 6 экстремумов Pos (min/max X,Y,Z) и 2 ID для Y (`Lowest/HighestRingID`) |
| 23 | `#593 BiggestRing` | OUT: индекс кольца с максимальной primary-интенсивностью |
| 24–25 | `#1163 → #1162` | служебные: значение → Hermite-Envelope желаемого наклона |
| 26–27 | `#1164 → #1164` | IN: `LegacyCode? = !SpecialPurpose::ForceSteep?` (один канал на два порта) |
| 28 | `#528 maxIntensity` | OUT: **baseline** (перезаписывает посчитанный на скане максимум!) |
| 29–30 | `#1165 → #1160` | служебные: «колец с последней смены pan» → линейная Envelope силы pan |

Порты 24/25 и 29/30 — внутренние scratch-каналы этого же экземпляра; `Rings: LocalDeviation #445`,
`Rings: SampleID #667`, `RingColor`, `RoadColor` `tagtracker` **не пишет** (в newmode они
остаются очищенными/стартовыми). Очистки массивов он тоже не делает — её делает
`Do_InitHighwayBuilder #327` (`Do_ClearRingLoops #399`), затем `Do_PlaceStarterRing #57` пишет
стартовую строку 0; `tagtracker` перезаписывает строки 0…N−1.

### 4.3 Проход A+B: baseline и набор колец

```
N := ftol(SampleCount);                              // доверяет порту 0
для i=0..N-1: x[i] := clamp(SampleIntensity[i], 0, 10); avg := mean(x); mx := max(x)
baseline := mx
если LegacyCode? <= 0 (т.е. ForceSteep?, тег [as-steep]):
    baseline := (mx <= 0.6) ? max(mx, 2*avg) : min(mx, 2*avg)
maxIntensity #528 := baseline                        // ← для обычных песен = raw max
```

Обычные песни (`ForceSteep? = 0`, `LegacyCode? = 1`) получают `baseline = mx`; в этом случае
`maxIntensity` совпадает со «свежим» максимумом, посчитанным при скане с точностью до краевых
6/5 сэмплов (в корпусе — совпадает везде). Для `[as-steep]` baseline — смесь max/avg, и
`maxIntensity` перестаёт быть просто максимумом.

```
acc := 0; m1 := 0; m2 := 0
для i=0..N-1:
    v91 := clamp(max(x[i]/baseline, MinVisSpeed 0.1), 0, 1)    // к baseline
    v58 := clamp(max(x[i]/rawMax,   MinVisSpeed 0.1), 0, 1)    // к raw max
    acc += AdjustedSpeed * v91                                  // 1.88662 * [0.1..1]
    m1 := max(m1, v91); m2 := max(m2, v58)                      // включая триггерный сэмпл
    пока acc >= 1:
        push ring { SongTime = i * SecondsPerSample,             // индекс i, без интерполяции
                    Intensity = m1, secondary = m2,
                    Pos/Rot = 0 }                                // заполнятся в проходе C
        if m1 > best: best := m1; BiggestRing := index
        acc -= 1
    после выхода из while: m1 := 0; m2 := 0
```

* **Число колец не задаётся длительностью или сложностью** — это интеграл
  `AdjustedSpeed × clamp(sample/baseline, 0.1…1)`: каждое пересечение `acc >= 1` рождает кольцо.
  При `AdjustedSpeed=1.88662`, `MinVisSpeed=0.1` минимум `0.1887` за сэмпл (5 сэмплов дают
  0.9435 < 1, поэтому не реже 6 сэмплов на кольцо); при интенсивности 1 — кольцо почти на каждом
  сэмпле (иногда 2 за один сэмпл, тогда
  `SongTime` у них одинаковый). `Rings: SongTime` = `i * SecondsPerSample` по **триггерному**
  сэмплу, без интерполяции; `Rings: Intensity` = максимум `v91` за окно кольца (триггерный сэмпл
  включён), всегда 0.1…1. `BiggestRing` — argmax именно этой primary-интенсивности.
* Симуляция всего корпуса 592 `.ash` этим правилом (`simulate_full.py`; rate-зависимые
  `AdjustedSpeed` и `SecondsPerSample` подставляются по частоте каждого файла из
  `Temp/trackgen-research/sim_per_rate.py`; допущения: float64, `rand` seed 1, ForceSteep=0,
  Sidewinder=0): **386 … 58 355 колец, медиана 10 518; 15.4 … 55.9 колец/с, медиана 40.7/с**.
  Это не точный ответ игры (live-прогона не было, float32-округления и `rand`-состояние могут
  дать ±1 кольцо), но порядок и разброс правдоподобны.
* Старый снимок графа (`NumRings=7811`, `LocalMaximaCount=2914`, `LocalMaximaPercentage=0.3730636`,
  `MaxSig=1764`, `BiggestRing=7553`) внутренне согласован: `2914/7811 = 0.3730636`. Песни с N=9302
  в корпусе нет (N до 76 988; 489 файлов ≥9302, 488 после NaN-отсечки), поэтому точное
  воспроизведение снимка невозможно; это, вероятно, радио/удалённый/старый трек.

### 4.4 Проход C: tilt, pan, Pos/Rot

Кольца идут по порядку; для каждого `j=0..size−1`:

```
cur := ring[j].Intensity;  prev := intensity предыдущего кольца
nSincePan++
if (cur > 0.6 && prev <= 0.6) || nSincePan > 400:
    bucket := (int(time + 0.5) % 10) / 10.0
    r := (rand() > 0x3FFF)                 // MSVCR71 rand; 0..0x7FFF
    panTarget := bucket > 0.7 ? -1.5 : bucket < 0.3 ? +1.5 : (r ? -0.7 : +0.7)
    nSincePan := 0

env := Envelope #1162(cur);  smPrimary   += (env − smPrimary)   * 0.04;  clamp ±0.7
env := Envelope #1162(sec);  smSecondary += (env − smSecondary) * 0.04;  clamp ±0.7
ring.field40 := (LegacyCode? > 0) ? smSecondary : smPrimary   // серия для максимумов

if size − j > 500:                                          // все, кроме последних 500 колец
    #1165 := nSincePan; panAccum += Envelope #1160(nSincePan) * panTarget

Rot[j] := (panAccum, smPrimary, sidewinder ? 1.57 : 0)
M := D3DXMatrixRotationYawPitchRoll(yaw = −panAccum, pitch = −smPrimary, roll = −roll)
Pos[j] := Pos[j−1] + D3DXVec3TransformCoord((0,0,3), M)     // накопление от (0,0,0)
обновить min/max X/Y/Z и их ID (старт 0)
```

`Envelope #1162` — **Hermite** (тип 2 в `ENV1`; `TCBS` — SoA `T,C,B`, здесь `T=[1,0,0,0,1]`,
`C=B=0`): ключи `x=[0,0.4,0.5,0.6,1.0]`, `y=[0.7,0.5,0,−0.5,−0.7]`, значения
`f(0.1)=0.695`, 0.2→0.67, 0.3→0.61, 0.4→0.5, 0.5→0, 0.6→−0.5, 0.7→−0.61, 0.8→−0.67, 1→−0.7
(линейная интерполяция дала бы 0.65 — именно 0.695 лежит в сохранённом `TCCF`). `Envelope #1160`
линейна: `x=[0,60] → y=[0,0.0051881]`; при `nSincePan` = 8 даёт 0.00069175 (совпадает с `TCCF`).
Итого наклон — плавно сглаженная (EMA 0.04) функция интенсивности, а pan — медленный
случайный дрейф с шагом ~0.005 рад/кольцо, включаемый на подъёмах интенсивности >0.6 или
каждые 400 колец. `Sidewinder` меняет только `Rot.z` (roll 1.57) — на путь не влияет,
так как поворот применяется к вектору `(0,0,3)`.

Геометрия `Pos` (знаки yaw/pitch, row-vector конвенция D3DX) проверена только симуляцией по
Wine-реализации `D3DXMatrixRotationYawPitchRoll`; это единственный не подтверждённый в игре
элемент. Всё остальное (число колец, SongTime, Intensity, максимумы) от неё не зависит.

### 4.5 Проход D: `Rings: LocalMaxima?` — значимость

Максимумы ищутся не по сырой интенсивности, а по **сглаженному tilt-ряду** `ring.field40`
(для обычных песен `smSecondary`; при `baseline=rawMax` он совпадает с `smPrimary`).
Каждый `field40` — монотонно убывающая функция интенсивности, поэтому локальный максимум ряда —
это локальный **минимум** интенсивности. Для `j=1..size−2`:

```
left := число последовательных предыдущих колец со строго большим field40 (не более 42)
right := число последовательных следующих колец со строго меньшим field40 (не более 42)
LocalMaxima?[j] := left * right                        // 0..1764
```

`LocalMaximaCount` = число `sig > 0`; `MaximumMaximaSignificance` = максимум (обычно 1764 = 42²;
в корпусе 591/592 файл даёт 1764, один (Delain) — 1260). Это и есть значение, по которому потом
`StatCollector` решает, где рождается блок: **LocalMaxima? > 0 = кольцо-«пик»**.

### 4.6 Проход E: запись и кто что получает

`tagtracker` в цикле выставляет `RingIndex := j` и пишет `Pos`, `Rot`, `SongTime`, `Intensity`,
`LocalMaxima?` для `j=0..R−1` (`R` — число колец); затем `LocalMaximaCount`,
`MaximumMaximaSignificance`, экстремумы, `BiggestRing` (и уже в Pass A — `maxIntensity = baseline`).
После цикла `RingIndex = R−1`, поэтому `NumRings := RingIndex+1` даёт точное число колец.

В newmode **не заполняются** `Rings: LocalDeviation #445`, `Rings: SampleID #667`,
`Rings: SampleIntensity`-столбец, `RingColor`, `RoadColor`, `DeviantIDs`. Их единственные
писатели — старый недостижимый код (`Do_StoreSampleData #670`, `Do_ShapeRingPath` и т.п.) или
state 6 для цветов. В частности `TrafficCommander` импортирует `LocalDeviation`/`SampleID`, но
в текущей сборке получит нули/стартовую строку. `Rings: SongTime` — не «время драйва» в
трафике: оно используется для синхронизации и перемотки (`BASS_SetPosition`/seek; см. §7.2).

---

## 5. После колец: центрирование, цвета, статистика и `TrafficPattern`

### 5.1 State 6 — `Do_CenterTrackAtOriginAndSetRingColors #596`

После `tagtracker` (state 2 → 6) `#596`:

1. Считает `Offset = ( −(minX+maxX)/2, −(minY+maxY)/2, −(minZ+maxZ)/2 )`.
2. Прибавляет `Offset` ко всем `Rings: Pos[j]` (loop по `NumRings`; `#628`).
3. Переписывает шесть экспортируемых границ (`SmallestX/BiggestX/LowestRingYpos/…`) на
   `offset + min/max` — поэтому после центрирования они симметричны относительно нуля
   (в снимке ±3044.59 X, ±1108.18 Y, ±9782.71 Z). Это и есть `Rings: Pos` в игре.
4. На каждом кольце пишет `RingColor #930` и `RoadColor #1035`.

**Цвет кольца.** В обычном (не elite) случае берётся `y = Rings: Rot[j].y` (сглаженный tilt):

| `y` | переход | `HighFactor` |
|---|---|---|
| `≤ −0.35` | purple → blue | `(y + 0.7)/0.35` |
| `−0.35 < y ≤ 0` | blue → green | `(y + 0.35)/0.35` |
| `0 < y ≤ 0.35` | green → yellow | `y/0.35` |
| `> 0.35` | yellow → red | `(y − 0.35)/0.35` |

`RingColor = lerp(colorLow, colorHigh, HighFactor)`. Палитры зависят от `PortalMode?` и
`isMechMode` (`PlayerCar_Sword::PortalColor`, `XX_gui::Color`, `MechColor0..4`). Условие выбора:
`(LeagueID<2 && BackgroundColorPreference==0) || (0<BackgroundColorPreference<3) || Freeride? ||
Ninja?` → обычный градиент; иначе **elite**-режим: серый цвет по линейному конверту `y` из
`[−0.7,0.7]` в `[0.8,0.15]` (Hermite с нулевыми TCBS = фактически линейный). `RoadColor`:
на белом фоне `1 − 0.25*(1 − RingColor)`, иначе
`0.05 * RingColor`. (Палитры — из switch-дерева #586/#682/…; полный перечень — в заметках
`highway-pipeline` §7.2.)

### 5.2 State 7 — единственный мост в игровой контент

`#979` (state 7) вызывает **`Do_GenerateSongStats #980` → импорт `StatCollector::Do_ResetStats`
(`Scores/StatCollector.cgr #1`)**; рядом `Do_CacheTrackData #1120` — пустой `ChannelCaller`
(no-op), и `#955` → state 8, где `#982` ставит `PrecentTrackCompiled := 1`. Это самый ранний кросс-групповой
потребитель аудио-данных: до него кольца уже построены, после него появляется `TrafficPattern`.
Второй импорт `Do_ResetStats` (`XX_StartHere::Do_GenerateSongStats #2775`) — мёртвый дубль.

### 5.3 `Do_ResetStats #1`: из колец в блоки

Порядок (по CHRP): `Do_InitTrack #22` → `Do_CharacterAndLeagueTrafficMods #904` →
`Do_CountColors #940` → `Do_SeeIfThisTrackHasA_Corkscrew #673` → `ResetNinjaRunStats` →
`Do_GeneratePowerups #1000` → … → `Do_CountNinjaCars`.

**Инициализация (`#22`).** Чистит `Stats: TrafficPattern #57` (Array Vector, курсор
`Index_TrafficPattern #58`), `TotalCarCount #60 := 0`. Затем **сидирует `Mersenne_Twister` #75
числом `StartGroup::OUT: PrecalcSongLength * 1000`** (`#76`) — это «трафиковый» RNG; он
используется для выбора полос. Второй twister `#1128` (сид от длины названия/исполнителя) —
легаси: его читает только недостижимый цикл `#1120`. (Действующий powerup-генератор
сидируется временем — см. ниже.)

**Строки трафика (`Do_NotATutorial #546`).** Для `i=0..NumRings−1`:

* кольца `i ≤ FirstPopulatedRing #73` (константа **11**, без писателя) не начинают блок;
* если `Rings: LocalMaxima?[i] > 0` — начинается цепочка: сканируются следующие подряд кольца
  с `LocalMaxima? > 0`, пока не кончится серия (или не достигнет длины **111**; в caterpillar-режиме
  длина 1) или не кончится массив; запоминается кольцо с максимальной значимостью
  (`RingToDieAt`), его значение (`CurrentChainStrength`) и `TrafficChainMin/Max = первое/последнее
  кольцо серии`;
* создаётся **одна** строка `Stats: TrafficPattern`: `(CurrentChainStrength, RingToDieAt, LaneID)`,
  `TotalCarCount++`; `LaneID := floor(MT #75 * NumLanes)` (обычно 3 полосы; 4 — DV/co-op/custom);
  `Traffic_isChainMax := 1`, `bEfficient := 1`, `TrafficChainMin/Max` запоминаются;
* внешний цикл перескакивает на последнее просканированное кольцо → следующая строка начинается
  после серии.

Следствие: **число блоков = число максимальных серий `LocalMaxima? > 0` после 11-го кольца**
(серии длиннее 111 делятся), а не число колец и не сложность. В `x` сначала лежит **значимость**
(не ColorID!), `y` — кольцо смерти, `z` — полоса.

**Раскраска (`Do_BalanceCarColors #518`).** Целевые доли цветов 0..3: **30 / 25 / 20 / 15 %**
`TotalCarCount` (красный 4 — остаток). Порог `T[c]` ищется hill-climb'ом по числу строк с
`PreviousThreshold < x ≤ T[c]`, `MaxNumTries=1764`; затем `x ≤ T0 → 0`, `≤T1 → 1`, `≤T2 → 2`,
`≤T3 → 3`, иначе 4. После этого `Do_StringChains #1326`: если соседняя строка отстоит по кольцу
меньше чем на 5 (`ring − previousRing < 5`), ей присваиваются **цвет и полоса предыдущей**
(«строка» из близких машин). Раскраска детерминирована от значимостей и длительности.

**Модификаторы персонажей/лиги (`Do_CharacterAndLeagueTrafficMods #904`, `#406`):**

* Ninja/Freeride → «mono-magic»: цвет 3 (yellow) или stone 7 по порогу `NinjaColorCutoff`
  (LeagueID 0/1/2 → 1/2/2; `GreyMode` 1/2/3 → −1/999/−999);
* `isMechMode`: 3→4, 1→2; `PortalMode?`: 0→1, 3→2, 4→2;
* `ThinTraffic?`/Ninja — разрежение: `Do_NeuterThisCar #680` при слишком близких машинах
  обнуляет строку в `(0,0,0)` (порог `#932(LeagueID)`: 11/11/6 колец; для non-Ninja ещё
  `2→1`, `0→1`); `LeagueID==1` (Pro) — `2→1` (4 цвета);
* `Do_CountColors #940` считает `TrafficColorCounts` по `y>0` **до** whites/wilds (поэтому канал
  не годится для живого счёта собранного; см. `gameplay-map`).

**Whites/wilds/powerups (`Do_GeneratePowerups #1000` → `#1155` + `#1143/#1289/#1524`).**
Сначала сохраняются `Old Color/Old Lane` (пост-модификационный снимок). Затем при
`!Ninja && !DoInitialRun && !isTutorial && !Freeride`:

* **whites**: `NumWhites = ROUND(NumRealCars * Chance_SpawnOnyxIvory)` (0.01/0.02/0.03 по лиге);
  случайные `FLOOR(RAND * NumRealCars)` позиции среди `x<6` получают `x := 7`;
* **wilds**: `ROUND(NumRealCars * WildChance 0.005)`, `x := 6.1`;
  здесь `RAND` — глобальный **незасеянный** Quest3D rand → **меняются каждый заезд**;
* **powerups**: `#1528/#1632 Do_SeedTwister` сидирует `Mersenne_Twister #1549` от **строки
  текущего времени** (`Time/date to string`, срезанной с индекса 7), а не от названия трека.
  Каждой строке `x<6` (кроме последних 3) делается 10 выборок и по порогам `Chance_Spawn*`
  назначается `QuestionBoxState` (Painter 10..14, Sort 3, Multiplier 2, BonusPoints — `(color+1)*100`,
  Storm 5..9, Wildburst 4); при `PlayerCanUseShoulder?` и т.п. строка может уйти на полосу 3.
  *Это расходится с прежним “powerups seeded by song title” в документации: сид от названия
  остался только у мёртвого `#1128`.*
* `#1601` копирует изменённые строки (`x>5` или `QBS>0`) обратно в `Stats: TrafficPattern` /
  `QuestionBoxState`.

Важно: при входе в заезд `SG:Do_ReturnToStart #20 → OneTime #19` сначала (slot 9) вызывается
`TrafficCommander::InitTrucks #53` — он рождает первые `MaxTrafficCount` машин (25; 15 в
`MinimalDetail?`; 100 в caterpillar) из **уже украшенного** `TrafficPattern`, а затем (slot 29)
`StatCollector::Do_ReseteWhiteWildBlocks #1156` восстанавливает цвета/полосы из `Old Color/Lane`,
обнуляет `QuestionBoxState` и **перебрасывает** whites/wilds/powerups. Итоговый паттерн —
после slot 29; уже рождённые в slot 9 машины могли видеть старый снимок. Это следует из
CHRP-порядка `#19`; живой проверки не было (открытый вопрос §8).

**Corkscrew (`Do_SeeIfThisTrackHasA_Corkscrew #673`).** После раскраски идёт ещё одно чтение
`MT #75`: с шансом ~0.25 (или `BiggestFullMaximaCount > 10000`) трасса получает «штопор» —
меняется только `Highway:Rings: Rot` на участке; на строки `TrafficPattern` это не влияет.

### 5.4 Как `TrafficPattern` становится машинами (`TrafficCommander`)

`TrafficCommander::InitTrucks #53` → `Do_PlaceInitialTraffic #208` → `Do_BirthCar` (обёртка
`#212/#1113/#1112/#240/#756`, тело `#207`):

* `CurrentStatCollectorCar := NextStatCarToBirth`, `Index_TrafficPattern := CurrentStatCollectorCar`;
  `RingToDieAt := y(TrafficPattern[row])`; `LaneID := z(...)`; `Type := x(...)`;
  `Traffic.PrecalcedArrayNum[slot] := row` — ключ «слот → строка паттерна»;
  `ChainspanStart/End`, `isChainMax`, `bEfficient`, `QuestionBoxState` копируются;
  `NextStatCarToBirth++`.
* `BirthLocation := RingToDieAt − ( (RingToDieAt − (CurrentPlayerRing + PlayerRingInterpolation))
  − (RingOffset + ExtraDistanceAheadOfPlayerSync) ) * laneSpeed(=1) * MasterTrafficSpeedScaler(0.6)`;
  `RingID := floor(BirthLocation)`, `RingInterpolation := frac(...)`. То есть машина рождается не
  точно в `y`: при нулевых смещениях это **40 % пути от игрока к `y`** (на 60 % не доходя до
  кольца смерти); дальше `TC:Do #0` двигает `RingInterpolation`.
* `MaxTrafficCount` (25/15/100) — число слотов; при исчерпании `NextStatCarToBirth` слот получает
  `State=0`. Машины, ушедшие назад, возвращаются в пул и рождают следующую строку.
* **`Rings: SongTime` / `SampleID` генератор трафика не читает.** Позиция блока — исключительно
  индекс кольца `y`; `Rings: LocalMaxima?` — единственный аудио-производный вход раскладки
  (плюс `NumRings`, `MaximumMaximaSignificance`). `ChosenDifficulty` в генерации не участвует
  (только мёртвый `TC#88`); `SongLevel`/`MaxSongLevel` — мёртвый `BASS_GetLevels`-путь.

`x` в `TrafficPattern` — **ColorID** только после `Do_AssignColors`; во время генерации это
значимость. Поэтому внешнему инструменту читать массив нужно после `Do_ResetStats` (state 7) и
учитывать строки `(0,0,0)` от thinning; окончательная раскраска/пауэрапы — после
`Do_ReseteWhiteWildBlocks` (slot 29).

### 5.5 Детерминизм: что от чего зависит

| артефакт | где | в `.ash`? | детерминизм |
|---|---|---|---|
| `SampleIntensity[]` | FFT-скан `Do_GetSamples` | **да** | да (аудио + версия) |
| `Rings: Pos/Rot/SongTime/Intensity/LocalMaxima?`, `NumRings`, `MaxSig`, `BiggestRing` | `tagtracker` | нет | да от массива (rand влияет только на pan/геометрию, не на count/максимумы) |
| `TrafficPattern`: число строк, `y`, `x`-значимость, цвета, chain spans | `SC:Do_ResetStats` | нет | да от `LocalMaxima?`/`NumRings`/`MaximumMaximaSignificance` |
| полосы `z` | `MT #75`, сид `PrecalcSongLength*1000` | нет | да (одинаковая длина → та же последовательность; тонкости float→seed не проверены) |
| corkscrew | один draw `MT #75` после полос | нет | да; меняет только `Rings: Rot` |
| whites (7), wilds (6.1) | `RAND`, `Chance_*` | нет | **нет — каждый заезд заново** |
| powerups `QuestionBoxState` | `MT #1549`, сид от **текущего времени** | нет | **нет (time-seeded)**; shoulder — ещё и `RAND` |
| `TrafficColorCounts` | `Do_CountColors` до whites | нет | устаревший счётчик (не для живого %) |

**Практический вывод:** `.ash` определяет **базовую раскладку** (сколько и где блоков, их
цвета до whites/wilds) через `LocalMaxima?`; но внутризаездная «декорация» (whites/wilds/
powerups) каждый раз новая. Кэш `.ash` не сохраняет ни кольца, ни `TrafficPattern` — при
повторном запуске всё это строится заново.

### 5.6 Поправки/замечания к прежним документам

* **`reversing-journal-gameplay.md` §10.8–10.9** — см. §3.6: FFT1024/512 бинов/42 бина на
  полосу; `SpectrumHit256` не пишется потому, что `GetChild(5..8)` выбрасываются.
* **«powerups seed from song title»** (`Docs/internals/gameplay-map.md` и
  `reversing-journal-gameplay.md`): в живом коде сид времени `#1549`; title-seeded `#1128`
  читает только мёртвый цикл. Требует живой проверки, но по графу так.
* **`Do_CountColors`** (уже описано в gameplay-map) — считает до whites; подтверждено.
* **`Rings: LocalDeviation`/`SampleID`** в newmode не заполняются (нули) — если кто-то читает их
  как «аудио-данные», он читает 0.
* **`Highway::Do_Reset`/`Do_PlaceNextRing`/`Do_Rings`** — пустые; правка `Rings` в рантайме
  идёт только через `tagtracker` при загрузке и `#596` центрирование.
* **`Do_CacheTrackData`/`BuildHighwayStats`** — no-op/progress; не «кэш трека».
* **`Do_BirthCar` name ambiguity**: в `TrafficCommander` пять каналов с именем `Do_BirthCar`
  (`#207` тело, `#212` корневая обёртка, стабы `#214/#365/#379`). `GetChannel` — линейный
  `_stricmp` по порядку индексов, т.е. по имени первым будет `#207` без bookkeeping. Как
  импорт-стабы разрешаются на самом деле — открытый вопрос; по ссылкам вызовы идут в обёртку
  `#756`, так что семантика обёртки подтверждена графом.

---

## 6. Проверки, воспроизводимость и степень уверенности

### 6.1 Что считается доказанным

* **Формат `.ash` и `HighwayFileDo`** — по дизасму `0x10001750` и Hex-Rays; корпус 592/592
  сходится с формулой размера/имени; отсутствие метаданных проверено поиском по байтам и кодом.
* **FFT-модель** — по дизасму `BASS_GetFFT256`/`BASS` и `BASS_PreCalcSong`; модель полос
  воспроизводит измеренные в §10.8 границы (42×43.0664 = 1808.79 Гц); поправка о 512 бинах
  подтверждается кодом `BASS_DATA_FFT1024`.
* **Графовая цепочка** — состояния `TrackCompilerState`, порядок state'ов, вызовы
  `tagtracker`, `StatCollector::Do_ResetStats`, `Do_CenterTrackAtOrigin`, сиды RNG, порты —
  чтение сырых `CHRP`/`CHLI` и декомпиляция CgrPy.
* **`tagtracker`** — дизасм `0x10002790`; формулы проходов A–E; Hermite-envelope подтверждён
  по `TCCF` 112 каналов; старый снимок согласован по числам (`2914/7811`, `1764=42²`).
* **`TrafficPattern`** — построчный разбор `SC:Do_ResetStats`/`Do_NotATutorial`,
  `Do_BalanceCarColors`, `Do_StringChains`, модификаторов, whites/wilds/powerups.

### 6.2 Что — симуляция или предположение

* **Число колец и форма для корпуса** — результат реимплементации `tagtracker` на Python
  (float64; `MSVCR71 rand seed=1`; `ForceSteep=0`, `Sidewinder=0`; `AdjustedSpeed` и
  `SecondsPerSample` — по частоте каждого файла): 386…58 355 колец, медиана 10 518. В игре
  не проверялось; float32-округления и состояние `rand` могут сдвигать
  ±1 кольцо, а `D3DXMatrixRotationYawPitchRoll`-конвенция (знаки) — единственная непроверенная
  часть геометрии. Все остальные поля колец от неё не зависят.
* **Доли 30/25/20/15 и цвета** — по графу; фактический результат зависит от `Do_StringChains`
  (склеивает близкие машины) и режима/лиги.
* **`Do_BirthCar`/`GetChannel`** и порядок `InitTrucks` (slot 9) до
  `Do_ReseteWhiteWildBlocks` (slot 29) — по CHRP-порядку и дизасму `GetChannel`, но в живой
  игре не проверены.
* **Powerups от времени, а не от названия** — по графу; противоречит старому тексту документации,
  нужна живая проверка (возможны особенности вычисления time-строки).
* Происхождение NaN-хвостов, BufferVault для радио, QuickTime-ветка — не выяснены.

### 6.3 Как воспроизвести

```
$env:AUDIOSURF_DIR = (Resolve-Path 'Audiosurf_Steam').Path
$env:PYTHONIOENCODING = 'utf-8'
Tools\CgrPy\cgrpy.cmd build_proj                       # 157 групп, 131255 каналов, 0 ошибок
cmd /c 'Tools\CgrPy\cgrpy.cmd query dec Highway 1152 --depth 4'
cmd /c 'Tools\CgrPy\cgrpy.cmd query dec Highway 0 --depth 8'
cmd /c 'Tools\CgrPy\cgrpy.cmd query value Highway HighwayCreationVersion'
cmd /c 'Tools\CgrPy\cgrpy.cmd query find "PreCalc|tagtracker|HighwayFileDo"'

# корпус .ash:
cmd /c 'Tools\CgrPy\cgrpy.cmd Temp\trackgen-research\agents\ash-format\corpus_report.py'

# симуляция колец:
cmd /c 'Tools\CgrPy\cgrpy.cmd Temp\trackgen-research\sim_per_rate.py'
```

ВАЖНО про `query switch`: у `ChannelSwitch` с дырами ветки нумеруются полем `CHRP`, а
`query switch`/`g.ports()` печатают их подряд. Для `Highway #934` настоящие case'ы —
`0:#935, 1:#936, 2:#937, 6:#978, 7:#979, 8:#982`, а не 0..5. `#985` — вообще только
проценты загрузки. Тот же CHRP-порядок проверен на заведомо известном `StatCollector #128`
(«сколько стоит блок каждого цвета»): `rp 0..8` → ветки `1,2,3,5,8,#310,#310,#310,#310`, что
совпадает с таблицей из `Docs/internals/playing-audiosurf.md`. Проверять `rp` в сырых `links`
(`branches2.py` в `highway-pipeline`).

Полные рабочие журналы с адресами, дизасмом, всеми дампами и скриптами (в `Temp/`, gitignored):

| направление | файл |
|---|---|
| `.ash` + `HighwayFileDo` | `Temp/trackgen-research/agents/ash-format/notes.md` |
| BASS/FFT/PreCalcSong/Levels | `Temp/trackgen-research/agents/audio-precalc/notes.md` |
| Highway.cgr, состояния, имена, `.ash`-путь | `Temp/trackgen-research/agents/highway-pipeline/notes.md` |
| `tagtracker` (нативный генератор колец) | `Temp/trackgen-research/agents/tagtracker/notes.md` |
| StatCollector → TrafficPattern → TrafficCommander | `Temp/trackgen-research/agents/traffic-gen/notes.md` |

Новые базы IDA (все в `Audiosurf_Steam/engine/channels/`, с комментариями и переименованиями):
`HighwayFileDo.dll.i64`, `BASS_PreCalcSong.dll.i64`, `87C266FD-…dll.i64` (FFT256),
`3B1F74D6-…dll.i64` (BASS core), `BASS_GetLevels.dll.i64`, `18616469-…dll.i64` (tagtracker),
`F5BF6106-…dll.i64` (Envelope). Старые `.i64` не пересоздавались.

---

## 7. Практические следствия для инструментов

### 7.1 Читать `.ash` снаружи

```
N = filesize // 4
values = struct.unpack('<%df' % N, data[:4*N])
maxIntensity = 0.0; maxID = 0
for i, v in enumerate(values):
    if v > maxIntensity: maxIntensity, maxID = v, i       # строго >, NaN игнорируется
```

Это ровно семантика загрузчика. Для свежего расчёта `maxIntensity` в игре брался по
`i∈[6,N−6]`; в 592 файлах корпуса `argmax` всегда внутри, поэтому значения совпадают.
Конечный префикс до первого NaN (`x != x`) — это `SampleCount`: кольца и `SampleCount` его и
используют. Но `TotalSampleIterations` остаётся полным N, а `CalcAverage` на загрузке
суммирует весь N — поэтому у двух NaN-файлов `Average Intensity` получается NaN. Для имён с
ведущими цифрами длительность отделяется от имени только проверкой `N = floor(L*rate/1024)`
(перебор rate); для файлов не из стока имя можно разбирать по известной длительности/частоте.

### 7.2 Подменить/сгенерировать трассу через `.ash`

Так как игра доверяет любому непустому файлу с правильным именем и строит всё из массива:

1. Взять `<cwd>\AudiosurfHC\` (в нашей копии — `Audiosurf_Steam/engine/AudiosurfHC/`).
2. Имя: `11` + `floor(L*100)` + `имя_файла_с_расширением` + `.ash`; `L` — реальная длительность
   песни (как её вернул BASS), не округлённая.
3. Массив: `N = floor(L*rate/1024)` float32 LE; для исходной песни `rate` — её частота
   (44100/48000/…). Можно взять из исходного `.ash` или вычислить из аудио.
4. Значения — `SampleIntensity` (сумма 12 полос, ≥0, практически 0…2; отрицательные/огромные
   клампятся в `tagtracker` до [0,10]). **Для обычной песни общее умножение всех значений на
   константу не меняет кольца**: `baseline = max`, все нормировки делятся на него. Оговорки:
   при `[as-steep]` (`ForceSteep?`) порог `mx <= 0.6` не масштабно-инвариантен; значения >10
   клампятся; масштаб меняет `maxIntensity`/`baseline`, а он же служит знаменателем реалтайм-
   `TotalSpectrumHitThisFrame` — если менять только `.ash`, не трогая звук, «громкость» в игре
   изменится. Менять нужно относительный профиль (форму волны intensities) или частоту/длительность (N).
5. Записать файл целиком (игра пишет не атомарно; лучше не оставлять недописанный файл).
   На следующем запуске state 0 увидит файл (size>0), прочитает его, а state 1 (сохранение)
   пропустит — ваш файл останется.

Что это даёт: можно получить произвольную раскладку колец/блоков (в пределах правил
`tagtracker`/`StatCollector`) без изменения аудио и без перехвата FFT. Ограничения: длина/имя
должны совпадать с песней (иначе промах кэша и перезапись), а `Rings: SongTime` привязан к
`i*SecondsPerSample`; при подмене N может разъехаться синхронизация с плеером/`SongTime`
(логика синхронизации — `#406 Do_CheckPrecalcSync_EVERYFRAME`: `Out of Sync = RunningTime_Seconds −
Rings:SongTime[RingIndex]`, `PlayerSpeedSyncFudge`).

### 7.3 Где читать/хукать готовую трассу

* **Самый ранний звук→геймплей**: `Highway::Do_GenerateSongStats #980` (state 7) →
  `StatCollector::Do_ResetStats #1`. После него готов `Stats: TrafficPattern #57` (+
  `TotalCarCount`, chain-массивы, `QuestionBoxState`, `TrafficColorCounts`).
* **Окончательный паттерн заезда**: после `StatCollector::Do_ReseteWhiteWildBlocks #1156`
  (slot 29 в `SG:Do_ReturnToStart #20 → OneTime #19`). После `Do_ResetStats` до него паттерн
  уже есть, но whites/wilds/powerups будут переброшены.
* **Кольца**: после state 2 (`tagtracker`) и state 6 (центрирование/цвета): `Rings: Pos/Rot/
  SongTime/Intensity/LocalMaxima?`, `NumRings`, `MaximumMaximaSignificance`, `BiggestRing`.
  `LocalDeviation`/`SampleID` в newmode — нули.
* **Сырые интенсивности**: `RingSamples: SampleIntensity #537` после state 0/загрузки `.ash`;
  полезно для собственной визуализации/предсказания без игры.
* Для трекера очков: не доверять `TrafficColorCounts` (считается после thinning, но до whites/wilds);
  читать `TrafficPattern`, пропуская `(0,0,0)`, и обновлять после `Do_ReseteWhiteWildBlocks`
  и `Do_ResetSimpleStats` (см. `stat-tracker-plan.md` и gameplay-журнал).
* При перехвате по имени помнить о неоднозначностях имён: `Do_BirthCar` (5 каналов),
  `Do_ResetStats` (мёртвый дубль в XX_StartHere), `Do_GenerateSongStats` (живой только в Highway).

### 7.4 Что важно для Quick Player / оффлайн-предсказания

* Для уже проигранных песен есть готовый `.ash`: не нужно декодировать аудио — можно
  симулировать `tagtracker` (см. `simulate_full.py`) и `StatCollector` (нужен полный набор
  формул из `traffic-gen/notes.md`) и получить раскладку до запуска игры; расхождение —
  whites/wilds/powerups (RAND/время).
* Для новых песен `.ash` создаст сама игра при первом проигрывании; внешний инструмент может
  посчитать интенсивности сам (FFT1024 + 12 полос 42 бина, `sqrt`, сумма) либо просто дождаться
  кэша.
* Версия кэша (`HighwayCreationVersion=1`) и точное имя — обязательные части ключа; при
  изменениях в игре стоит ожидать смены версии/формата. Формат `.ash` не имеет ни магии, ни
  длины внутри — распознавать файл можно только по имени/размеру.

---

## 8. Открытые вопросы

1. **BufferVault для радио** (`#907/#908`, `isRadioSong?`): в стоковом графе у vault нет ни
   `BUFV/BUFS`, ни писателей; кто его наполняет — не найдено. Ветка к обычному `.ash` не относится.
2. **Происхождение NaN-хвостов** в двух `.ash` (0xFFFFFFFF); вероятно FFT/BASS-сбой или
   прерванный скан. Сама обработка (`Do_CountSamples` по `'#'`, обрезка до префикса) доказана.
3. **Живая проверка геометрии `tagtracker`**: знаки/конвенция `D3DXMatrixRotationYawPitchRoll`
   и float32-округления; симуляция даёт правдоподобные диапазоны, но не сверялась с живыми
   `Rings: Pos/Rot`. Также неизвестно состояние `rand` в MSVCR71 (влияет только на pan/форму).
4. **Powerups: time-seed vs title-seed.** Граф говорит, что активный `#1528/#1549` сидируется
   строкой времени; старый текст доков — от названия. Нужна проверка в игре (возможно,
   time-строка вычисляется не так, как кажется, или есть второй путь).
5. **Порядок `InitTrucks` (slot 9) до `Do_ReseteWhiteWildBlocks` (slot 29)**: первые 25 машин
   рождаются из паттерна до переброса whites/powerups; чем это оборачивается на практике — не
   проверялось.
6. **`Do_BirthCar` по имени**: `GetChannel` — линейный `_stricmp`; первым найдётся `#207`
   (тело без bookkeeping), а не обёртка `#212/#756`. Как импорт-стабы реально резолвятся — нужен
   рантайм-пробник; на хуки по имени это влияет.
7. **`maxIntensity` после state 2**: `tagtracker` перезаписывает его `baseline`; для обычных
   песен это raw max (с точностью до клампа и краёв), для `[as-steep]` — смесь. Меняет ли это
   наблюдаемый `TotalSpectrumHitThisFrame`/menu — не измерялось.
8. **`Average Intensity #508`** после загрузки `.ash` с NaN-хвостом становится NaN (сумма);
   кто его реально читает (TrafficCommander/SetPiecesBlack2) и мешает ли это — не проверено.
9. **`LocalMaximaPercentage #583`** имеет внешнего читателя (`Stage/XX_Camera #328`), но жива ли
   цепочка — не трассировалось; внутри Highway читателей нет.
10. **QuickTime-ветка** (`UseQuickTimeFFT?`, `QuickTime_GetFFT`, `precalcQuickTimeFFTMode`)
    не проверялась; общий save/load через тот же `HighwayFileDo` и `#862` подтверждён по коду.
11. **Мёртвые/недостижимые пути** (`Do_ShapeRingPath #418/#942`, `Do_FindLocalMaxima #958`,
    старый `Do_CreateRings #534`, `Do_StoreSampleData #670`, `FoundPrecompiledHighwayFile? #1090`,
    `HighwayBuildState #864`, `BuildHighwayStats #993`, `Do_CacheTrackData #1120`) — оставлены как
    исторические окаменелости; их наличие не значит, что они работают. Проверка достижимости —
    BFS по ссылкам от `{Highway #0, #327, #313}`, `StatCollector #1`, `TrafficCommander #0`.
12. **Точный текст `#` в `Value to Text`** и поведение `__ftol2` на NaN/переполнении — по
    использованию/знанию CRT, нативный семантический разбор оператора не делался.

---

## 9. Адреса и артефакты (краткая шпаргалка)

| что | где |
|---|---|
| `Aco_HighwayFileDo::CallChannel` / ctor | `HighwayFileDo.dll` `0x10001750` / `0x10001180`; порты 0–8 |
| `Aco_BASS_PreCalcSong::CallChannel` | `BASS_PreCalcSong.dll` `0x10001170` |
| `Aco_BASS::PreCalcSong` (vtable+0xB0) | `3B1F74D6-…dll` `0x10001320` |
| `Aco_BASS_GetFFT256::CallChannel` | `87C266FD-…dll` `0x10001900` |
| `Aco_BASS::GetSpectrumFFT512` (vtable+0x98) | `3B1F74D6-…dll` `0x10002260`; `BASS_DATA_FFT1024=0x80000002` |
| `tagtracker::CallChannel` / ctor | `18616469-…dll` `0x10002790` / `0x100015b0` |
| `Aco_EnvelopeChannel` (Hermite = тип 2) | `F5BF6106-…dll`: `CallChannel`/`ChangeInterpolation`/`Her` |
| `Highway` state switch | `#934` (CHRP: 0,1,2,6,7,8); состояния `#931`; проценты — `#985` |
| `Highway` main data | `#537 SampleIntensity`; `#319 Total`; `#383 Samples/s`; `#1156 Seconds/sample`; `#381 AdjustedSpeed`; `#528 maxIntensity`; `#588 MaxIntensitySampleID` |
| Кольца (`Rings` table #792) | `#182 Pos`, `#183 Rot`, `#320 SongTime`, `#341 Intensity`, `#644 LocalMaxima?`, `#930 RingColor`, `#1035 RoadColor`; `#65 NumRings`, `#564 LocalMaximaCount`, `#722 MaximumMaximaSignificance`, `#593 BiggestRing` |
| `TrafficPattern` | `Scores/StatCollector.cgr` `#57`, cursor `#58`, `#60 TotalCarCount`, `#487/#489 ChainMin/Max`, `#1414 isChainMax`, `#1731 bEfficient`; `#1 Do_ResetStats` |
| Traffic runtime | `Actors/TrafficCommander.cgr` `#0 Do`, `#53 InitTrucks`, `#208`, `#212/#756`, `#207`, `#4 MaxTrafficCount`, `#888 PrecalcedArrayNum` |

Вспомогательные артефакты (короткие, воспроизводимые):
`ash_format.py` (эталонный reader/writer), `simulate_full.py` (реимплементация `tagtracker`) и
`sim_per_rate.py` (тот же расчёт с rate-зависимыми `AdjustedSpeed`/`SecondsPerSample` по каждому файлу — именно он даёт числа §4.3),
`band_model.txt` (сетка полос 44.1/48 кГц и калибровочная сетка), `state_table.tsv`
(состояния Highway), `corpus_verification.tsv` (592 строки).
