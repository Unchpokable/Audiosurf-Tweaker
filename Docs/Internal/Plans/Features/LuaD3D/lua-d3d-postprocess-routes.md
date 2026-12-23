# Маршруты `object:on_postprocess` в Lua API 10: покрытие сцены

Дата: 2026-12-23. База: `c0c6ab8` (принятый API 10) и `f6c0172` (приватный
harness). Работа ведётся в `feature/d3d-lua`; номер API остаётся 10, публичные
имена `tw.*` не менялись.

**Статус.** Маршруты для основного полотна дороги, разметки, бортов, решётки
плиток и всех моделей машины игрока реализованы в
`TweakerPlugin/src/lua/lua_d3d_pass.cxx`, покрыты статическими
доказательствами CgrPy и офлайн-проверками (`d3dtest`, `ljtest`). Проба
`dx_api10_object_routes_probe` собрана `twllink`, подписывает главные корпуса
всех ветвей `PlayerCarType` (плюс Portal Mode) и рисует полосы на трассе для
проверки перекрытия. Игровые прогоны подтвердили вызов всех пяти новых
маршрутов, проекцию полос на дорогу, перекрытие штатным блоком и смешение
цвета полос с отложенным прозрачным блоком.
Контрольный трафик `#4339/#4368` сохраняет прежнюю точку. В общей точке
эффект дороги выполняется перед трафиком.

## 1. Что изменено в коде

`k_postprocess_routes` задаёт правила захвата и порядок выполнения в общей
точке. К контрольному трафику добавлены пять маршрутов.

| id | Маршрут | `.capture` | Обязательный маркер | `.destination` | `.execute` | `.meshes` |
|---:|---|---|---|---|---|---|
| 0 | Полотно дороги | `world \| road_surface_scope`, без трафика и вторичных проходов | `road_surface_scope` (`#144`) | `#523 Do_RenderRoad` | `world`, без трафика и вторичных проходов | пусто |
| 1 | Трафик | `world \| traffic`, исключения `player \| radial \| player_reflection \| bloom \| traffic_reflection` | `traffic_reflection_scope` | `#523 Do_RenderRoad` | `world`, без трафика и вторичных проходов | `#4339 / #4368` |
| 2 | Разметка | `world \| lane_lines_scope` | `lane_lines_scope` (`#1027`) | `#1027 Do_LaneLines` | то же | пусто |
| 3 | Борта/обочины | `world \| shoulder_lines_scope` | `shoulder_lines_scope` (`#967`) | `#967 Do_ShoulderLines` | то же | пусто |
| 4 | Машина игрока — все модели | `world \| player_scope`, без трафика и вторичных проходов | `player_scope` (`#1`) | `#1 Do_RenderPlayer` | то же | пусто |
| 5 | Плитки/transition blocks | `world \| puzzle_blocks_scope` | `puzzle_blocks_scope` (`#1920`) | `#1920 Do_RenderPuzzleBlocks` | то же | пусто |

Маркеры (`channel_marker`) добавлены в `g_scope_markers`:
`Render_IndustrialTunnel #144 Do_RenderRoadSurface`, `#1027 Do_LaneLines`,
`#967 Do_ShoulderLines`, `#1920 Do_RenderPuzzleBlocks`. Отдельного маркера
модели больше нет: основной проход машины уже обозначен существующим
`RenderCommon #1 Do_RenderPlayer` (`player_scope`), а все ветки
`PlayerCarType` и Portal Mode исполняются внутри него. `g_scope_markers`
стал массивом указателей на именованные маркеры, чтобы назначения и области
захвата можно было читать по именам. Общая логика `wrap_marker`,
`select_route`, `dispatch_at`, очередей и лимита 256 не менялась.

Глобальная классификация `render_pass()` не менялась: новые маркеры имеют
`kind::unknown`. `on_geometry` дороги, разметки, бортов и плиток по-прежнему
видит `"unknown"`; все основные модели игрока сохраняют `"main"`; внутри
любого `on_postprocess` возвращается `"unknown"`. В `lua_d3d.cxx` сравнений с
индексами каналов не добавлялось.

## 2. Матрица покрытия

Обозначения: **поддержан** — маршрут есть в коде, подтверждён статическими
доказательствами и офлайн-тестами (для новых маршрутов игровая проверка ещё
впереди); **поддержан (ранее)** — принят в игре до этой работы;
**отсутствует** — в текущем графе/режиме нет draw; **кандидат** — видимый
draw, для которого нужен новый маркер/маршрут или отдельная проверка;
**ограничение API** — текущий контракт захвата/переноса не подходит.

### 2.1 Дорога

| Элемент | Normal / Minimalist | Классификация | Условия и ссылка |
|---|---|---|---|
| Основное полотно `Render_IndustrialTunnel #7477 ZZRoadSurfaceWhite` | N шаг 31/49; M шаг 9/21 | **поддержан** (overlay; ждёт игры) | `#523 → #6240 If RoadVisible → #144 → #158 → #216/#7477 → #7485 → #2073`; LOD `#2071/#2132/#181` (Tune_Wall). `#144` — область захвата, выход `#523` — назначение. |
| Разметка: `#1240 IT_LaneLine1`, `#7486 IT_LaneLineLeft`, `#1353/#1191 IT_LaneLine3`, `#1036 IT_LaneLine4` | N шаг 20; M шаг 4; 4 полосы добавляют `#1353` в обоих пресетах | **поддержан** (overlay; ждёт игры) | `#1027 Do_LaneLines` — одновременно область захвата и назначение. Геометрия — Tune_Wall через `#2098/#2102/#2110/#2106/#2114`; `#1191/#1353` прозрачны (`SUTR=1`), все пишут Z (`ZBUF=0,ZBWR=1`). |
| Борта/обочины: `#5713 SolidPipe_Rail`, `#6423 SolidPipe` | N шаг 23 (до трафика/дороги); M шаг 10 (после дороги) | **поддержан** (overlay; ждёт игры; порядок зависит от пресета) | `#967 → #6239 If RoadVisible → #969 → #524 → #6405 → #5693 → объекты`; поверхности за `ChannelSwitch` по `WhiteBackground?`, геометрия Tune_Wall по `Detail`/`MinimalDetail?` (`#5705/#6416/#7436/#7420`). Назначение — выход `#967`. |
| Опоры `#4400 Do_RenderRoadSupports` | N шаг 12; M отсутствует | **отсутствует** | Пустой `ChannelCaller`, детей и draw нет; маршрут не нужен. |
| Прямой вызов Tune_Wall `#5067 RoadCliffExtended` и прочие cliff Tune_Wall (`#4797/#6709/...`) | N и bloom pre-pass; `#5067` — one-shot (`OneTime #7367`) | **ограничение API** | Нет `3D Object`/`Surface`: object-hook `object3d_ch` не видит вызов; вне `#144/#1027/#967`; не per-frame draw. |
| Дубликат дороги `#7516 ZZRoadSurfaceWhite` (`#7506 Do_RenderSolidRoad`) | только Normal, bloom pre-pass (`#1600 → … → #7562 → #7506`) | **не входит в маршрут** | Тот же `#2073/#181`, но другой контекст; отсечён `k_world_stage_exclusions` (bloom). |
| `Do_RenderRoadclif #108` (утесы и дальние стены) | N; в Minimalist нет | **кандидат / ограничение** | Смешанные Tune_Wall и объекты; не входит в выбранные области; нужен отдельный анализ веток. |

### 2.2 Решётка под машинкой

| Элемент | Normal / Minimalist | Классификация | Условия и ссылка |
|---|---|---|---|
| Четыре batch-объекта `#3573 TileIcon_TuneForest1`, `#3692 …3`, `#3970 …2`, `#4141 …4` | N шаг 37/49 (после `#6972`); M шаг 13/21; оба — внутри `#1920` | **поддержан** (overlay; ждёт игры) | `#1920 → #520 → RenderCommon #2 → #155 → #1322`; 4 `Tune_Forest` draws по 16 спрайтов; `NotFlashVideo? && !Freeride? && ShowPuzzle?`; без LOD-веток. Область и назначение — `#1920`. |
| Transition blocks `#2608 zzTransitionBlockOutline → #4368` | оба пресета внутри `#1920`; в Normal (`RenderBloom?`) ещё и bloom pre-pass | входит в область маршрута `#1920` (overlay); `capture_mesh` не заявлен | `#1923 → RenderCommon #3528 → #177 → #2608 → #2609 Surface → #4368` (opaque, `ZBUF=0,ZBWR=1`); Normal pre-pass `#1637/#3528` вне `#1920` и отсечён scope. |
| Номера плиток `#2143 → #4519` | N шаг 38, но `#4519` пуст; M не вызывает | **отсутствует** | `#4521 TileNumbers` (`3DTextFromTexture`) — сирота без родителей; не «3D-индикатор над машиной». |
| Старый per-tile `PuzzleBlock #164` и `#2602 puzzleBlockFilled`/`noTransparency` | нет родителей | **отсутствует** | В текущем графе не рисуются. |
| `capture_mesh`/`replace` для плиток | — | **ограничение API** | `Tune_Forest`: 16 спрайтов в одном object, `VRFL=0x142` (`XYZ\|DIFFUSE\|TEX1`), stride 24, нет `NORMAL`, VB переписывается `D3DLOCK_DISCARD`, back-to-front сортировка; нет per-tile draw. |

### 2.3 Машина игрока — все модели

Все ветки `PlayerCar.cgr #154 Do_Render` исполняются внутри
`RenderCommon #1 Do_RenderPlayer` (маркер `player_scope`). Поэтому один
общий маршрут покрывает весь парк машин; отдельный маркер модели не нужен
и убран. `PlayerCarType` формируется из `PlayerCar #188`:
при `isMechMode == 0` это `#135(StartGroup::PlayerVehicleType)`, при
`isMechMode != 0` — `#203/#169` = **2 (Beatmobile)**. Ниже — все 16 ветвей
`#3`/`#154` и Portal Mode.

| PCT | Модель, entry | PVT по `#135` | 3D Object / Surface | Геометрия | FVF | Прозр. Surface | Главный объект |
|---:|---|---|---:|---|---|---:|---|
| 0 | `PlayerCar_Rocket2::Do_Render #433` | 6, 7, 13, 18 | 13 / 15 | 15×ObjectData | `0x312` | 0 | `#1 Rocket2_StaticFront` (1534 верт.) |
| 1 | `PlayerCar_Skinny::Do_Render #74` | — | 4 / 4 | 4×ObjectData | `0x112` | 0 | `#1 Cockpit` (155 верт.); PVT не отображается на PCT1 — статически недостижима из меню |
| 2 | `RenderCommon::Do_RenderBeatmobile #2870` | 8 (+ mech) | 9 / 9 | 16×Tune_Thruster | — | 7 | `#4724 PlayerTubeCar1`, `#5101 CloneCar_DynamicTube` — процедурный корпус; +7 `ThrusterObjectInner*` |
| 3 | `RenderCommon::Do_RenderPlayerSlug` — канала нет | — | 0 | — | — | — | мёртвая ветка |
| 4 | `PlayerCar_Ovol::Do_Render #74` | 3 | 9 / 36 | 36×ObjectData | `0x312` | 0 | `#473 Ovol` (1052 верт.) |
| 5 | `PlayerCar_Sword::Do_Render #74` | 5, 15 | 10 / 26 | 26×ObjectData | `0x312` | 0 | `#285 Sword` (3584 верт.) |
| 6 | `PlayerCar_Rocket::Do_Render #74` | 17 | 13 / 30 | 30×ObjectData | `0x312` | 0 | `#40 RocketCar` (2180 верт.) |
| 7 | `PlayerCar_DragWarp::Do_Render #74` | 2 | 11 / 13 | 13×ObjectData | `0x312` | 0 | `#314 DragWarp` (1205 верт.) |
| 8 | `PlayerCar_Sword2::Do_Render #357` | 10 | 10 / 13 | 13×ObjectData | `0x312` | 0 | `#281 sword2` (2018 верт.) |
| 9 | `PlayerCar_Sword3::Do_Render #357` | 0 | 10 / 13 | 13×ObjectData | `0x312` | 0 | `#62 Sword3` (3198 верт.) |
| 10 | `PlayerCar_Ovol2::Do_Render #76` | 16 | 9 / 18 | 18×ObjectData | `0x312` | 0 | `#473 Ovol2` (880 верт.) |
| 11 | `PlayerCar_Boomer::Do_Render #74` | 9 | 17 / 29 | 22×ObjectData + 14×Tune_Thruster | `0x312` | 21 | `#41 Cockpit` (3076 верт.); +7 `ThrusterObjectInner*` |
| 12 | `PlayerCar_Vegas::Do_Render #338` | 4 | 10 / 11 | 11×ObjectData | `0x312` | 0 | `#1 VegasCar` (1719 верт.) |
| 13 | `PlayerCar_Boomer2::Do_Render #386` | 1, 14 | 18 / 20 | 13×ObjectData + 14×Tune_Thruster | `0x312` | 15 | `#1 Boomer2` (2565 верт.); +7 `ThrusterObjectInner*` |
| 14 | `PlayerCar_RocketPro::Do_Render #433` | 11 | 16 / 21 | 21×ObjectData | `0x312` | 0 | `#537 MonoProCockpit` (1653 верт.) |
| 15 | `PlayerCar_EraserElite::Do_Render #74` | 12 | 11 / 16 | 16×ObjectData | `0x312` | 0 | `#81 EraserEliteCar` (2361 верт.) |
| — | `PlayerCar_Sword::Do_RenderPG #397` (Portal Mode) | любой при `PortalMode?` | 3 / 31 | 31×ObjectData | `0x112` | 0 | `#357 PortalGun.3ds`, `#566 PortalGun_2_Open.3ds`, `#616 SurferBoard.3ds` |

Счётчики — уникальные каналы, достижимые из entry соответствующей ветки;
`Tune_Thruster` в строках 11–13 — общие 7 объектов, поэтому сумма по строкам
больше числа уникальных объектов. Всего из `#154` достижимо 170 вхождений
`3D Object` (156 уникальных) и 274 вхождения `Surface` (253 уникальных), из
них 43 вхождения/23 уникальных `Surface` с `SUTR=1`; плюс 3 объекта/31
поверхность Portal Mode. (В §5.3 старого отчёта итог «291 Surface / 29
прозрачных» не воспроизводится этим перечислением; вероятно, там считались
варианты switch-поверхностей иначе.)

| Элемент / режим | Normal / Minimalist | Классификация | Условия и ссылка |
|---|---|---|---|
| Основные модели, все 14 PVT-достижимых ветвей + Portal Mode | N/M, зависят от выбранного корабля | **поддержан** (overlay; ждёт игры) | Захват `world \| player_scope`, назначение — выход `#1`. Все ветки `#154` (и оба прототипа Portal) входят в один scope; путь `#1 → #484 → #273 → #5675 → #5973 → #5882 → PlayerCar #154 → #3/#188 → выбранный entry`. |
| Skinny `PlayerCar_Skinny #74` | только если ветка будет вызвана напрямую | **ветка есть, PVT не выбирает** | `#135` не возвращает PCT1 ни для одного `PlayerVehicleType` 0–18; в `VehicleSelector_RenderVehicle` загрузки Skinny тоже нет. Если ветка всё же достигнута (напр. отладочно), generic-маршрут её покроет; live не проверено. |
| `PlayerCarType == 3` (`Do_RenderPlayerSlug`) | — | **отсутствует** | Канала `RenderCommon::Do_RenderPlayerSlug` нет; ветка мёртвая. |
| `isMechMode != 0` | N/M | **поддержан** (overlay) | `#188` выбирает `#203 → #169` = 2 → `RenderCommon::Do_RenderBeatmobile`; тот же player scope. |
| `PortalMode?` | N/M в любом режиме с порталом | **поддержан** (overlay) | `#154` вызывает `PlayerCar_Sword::Do_RenderPG #397`; 3 объекта/31 поверхность, FVF `0x112`, opaque; всё внутри `#1`. |
| `Freeride? && FreerideType == 1` | N/M | **не рисует машину** | `#154` пропускает всю ветку; callback не вызывается, очередь пуста. |
| `useClone?` (Boomer/Boomer2/Beatmobile) | N/M; PVT 9, 1, 14 (Boomer, Boomer2, Cooperative/DoubleVisionElite) | **поддержан** (overlay; счётчики draw удваиваются) | `#74`/`#2870` повторно рисуют те же объекты и `TuneThruster::Do_RenderPlayerThrusters` для клона; оба прохода внутри player scope, порядок сохраняется, лимит 256 общий. |
| Прозрачные панели Boomer/Boomer2 и внутренние `Tune_Thruster` | N/M, внутри `#74` | **поддержан** (overlay; ждёт игры) | 14+8 аддитивных поверхностей корпусов и общая `Surface #25` (`Tune_Thruster`, `SUTR=1`, 5/6, `ZBUF=0,ZBWR=1`) на 7 объектах. `on_postprocess` вызывается и для transparent-pass; фильтровать по `state:geometry()`. |
| Отражение и радиальный blur всех моделей | N (отражение при RoadVisible; radial при RenderRadialBlur) | **кандидат** (отдельные маршруты; сейчас исключены) | Для всех 16 PCT `#5` и `#1` — отдельные switch-entries (`Do_RenderReflection*` / `Do_RenderForRadialBlur*`), вне `RenderCommon #1`; `player_reflection_scope`/`radial_scope` исключены. |
| Bloom `Do_RenderPlayerCarBlack` | N при bloom | **не модель игрока** | Для не-mech/не-portal рисует `TuneCar_Shadow #3088`, не `Do_Render`; отдельный кандидат/ограничение. |
| Меню `VehicleSelector_RenderVehicle` | в меню выбора | **исключено** | Для большинства моделей импортирует те же `Do_Render`, для Boomer/Boomer2 — `Do_RenderSolo`; ни один вызов не входит в `RenderCommon #1` (`player_scope`), поэтому маршрут не активируется. |
| Внешняя тяга `#4759 Do_Thrusters` / `TuneThruster::Do` | N шаг 35, M шаг 12 (после `#1`) | **кандидат** отдельным маршрутом | Рисуется после `#1`; у Boomer/Boomer2/Beatmobile часть тяги находится внутри `#74` и уже покрыта общим маршрутом, внешний `#4759` — нет. |
| Тень игрока `#1282`, `TrafficHusks #2070` | N, но целевые `#1969`/`#22` пусты | **отсутствует** | Пустые `ChannelCaller`; `TrafficHusk #13` без родителя. |
| `capture_mesh`/`replace` для моделей игрока | — | **ограничение API** | 14 достижимых моделей — `0x312`/48 или `Tune_Thruster`; только Skinny и Portal Mode имеют `0x112` (4 и 3 объекта), но VB/IB/usage/содержимое не проверялись. `meshes` пуст; live-трассы нет. |

### 2.4 Трафик

| Элемент | Normal / Minimalist | Классификация | Условия и ссылка |
|---|---|---|---|
| Основной блочный трафик `#4339 BlockCarrierTruck_11 / #4368` (`isChainMax=1`) | N шаг 27; M шаг 7 (через `#7359`) | **поддержан (ранее)** | Контрольный маршрут: `#6434 → #3/#4/#5194/#4325 → #4339 → #4342 → #5451/#4368`; отражение `#5489` под `#152 If` обязательно; dest `#523`; `capture_mesh`/`replace` для пары `#4339/#4368`. |
| Тот же `#4339`, но `isChainMax=0` → `Primitive #6011` | N/M там же | **поддержан** (overlay, тем же маршрутом) / **ограничение API** для capture/replace | `#4342` переключает `#6011`/`#5451`; `Primitive` не имеет сериализованного меша, пара в `meshes` не входит. |
| Отражение трафика `#5489` | N/M при условиях `RingDist/Detail/RoadVisible` | **кандидат** (отдельный маршрут; сейчас намеренно исключён) | Тот же `#4342/#4368`; `#152` — единственный родитель `#5489` и обязательный маркер; отражение исключено `traffic_reflection_scope`. |
| Другие типы трафика `#63/#82/#98/#115/#131/#147` и `#154/#102` | нет родителей | **отсутствует** | Ветки мёртвые; `Traffic: Type` попадает только в цвет. |
| Billboard `UseBillboardTraffic? → TrafficStack1 #5803` | по умолчанию выключен (нет `textures/traffic.png` в исследовательской копии); при включении — оба пресета | **отсутствует по умолчанию**; при включении overlay кандидат, capture — ограничение | `#201/#4325 → #5802 → #5803 → #5818 Surface → Primitive #5804`. |
| Portal cube `#591 cube.3ds` | N/M при `PortalMode? && Type==7` | **поддержан** (overlay в ветке трафика, статически) / **кандидат** capture | Внутри `#6434`; объект `#591`, не `#4339`; пара `#591/#657` в `meshes` не заявлена. |
| QuestionBox powerup `#5578 PowerupIcon` (`Primitive #5579`) | N шаг 21, M шаг 5; до трафика и дороги | **кандидат** (нужен маркер `#4491`) / ограничение capture | `#4491 → #4492 → #5386 → #5403 → #3415 → #5342 → #5578`. |
| Стрелки `PusherArrow #5223`, `EraseIcon #5369/#5936` | N шаг 43, M шаг 16; условия `ThrowTilesDirection/ShatterStorming/DumptyScoopDown` | **кандидат** (маркер `#4486` есть в обоих пресетах) / ограничение capture | `#4486 → #4487 → #5242`; `Primitive #5224/#5370/#5937`, `SUTR=1`; порядок относительно блоков/очков различается. |
| `TrafficBoxBlurShadows #5677`, `Do_TrafficLight` | N шаг 32; точки света отдельно | **кандидат / не исследовано как отдельный объект** | Не входит в текущие маршруты; свет без геометрии; blur shadows — отдельный проход. |

### 2.5 Кольца и окружение

| Элемент | Normal / Minimalist | Классификация | Причина / ссылка |
|---|---|---|---|
| Neon rings `neon forest #1085` / `neonForest_BlackClear #1301` | N `#776` шаг 45; M `#7361 → #776` шаг 18; только `!IsCombatMode?` | **кандидат** (маркер `#776` общий; overlay) / ограничение capture | `Tune_Forest #2122/#2123/#837` (50/100/400 спрайтов), `SUTR=1`, `ZBUF=0`; порядок относительно score различается. |
| Дальние кольца `#647` | только N, ветка psych (`#769 → … → #693`) | **кандидат** (отдельный маркер `#665/#1414`) / ограничение capture | Tune_Forest #662. |
| Background set pieces `#6955`, color runners `#6128` | только N, вызовы на месте, но пустые | **отсутствует** | Пустые `ChannelCaller`. |
| Debris/fireworks `#1932`, cloud particles `#6823` | только N (условия Detail/WhiteBackground) | **кандидат** / ограничение capture | Tune_Forest; отдельные границы `#1932/#6823`, перед bloom/clear. |
| Stations `#6641` | только N; `Detail 0` пусто; `#6642 Z Clear` после | **кандидат** | Смешанные Tune_Thruster/Primitive/ObjectData; граница до `#6642`. |
| Wire globe `#2821 → #4437 deathstar.3ds` | только N; `!MinimalDetail && !UseCustomSkySphere?`; `#4160 Z Clear` после | **кандидат** | Реальный ObjectData; нужен отдельный маршрут до clear. |
| Sky sphere/globes `#2707` | только N; несколько веток `DesiredBackground/Use*` | **кандидат** | Много условий и объектов; требует проверки каждой ветки. |
| Finish line/squid `#4266`, set pieces `#6787` | только N; условия видимости/Detail/SongLength | **кандидат** | Сложные условия; отдельные маркеры. |
| Boss/minions `#361/#362`, missiles `#354` | только N, пустые вызовы | **отсутствует** | Пустые `ChannelCaller`. |
| Laser blasts `#85` | только N, `Lifetime>0` | **ограничение API / кандидат** | Tune_Wall `LaserShotRail #78`; процедурная геометрия. |
| Ninja helper `#6970` | N шаг 33, M шаг 15; `NinjaHelpersActive?` | **кандидат** (маркер общий) / ограничение capture | 3 общих объекта, Primitive #5. |
| Player shadow `#1282`, traffic husks `#2070` | только N; цели пусты | **отсутствует** | `#1969`/`#22` пустые. |
| Road-side cliffs/direct Tune_Wall | N / bloom pre-pass | **ограничение API** | См. 2.1: нет `3D Object`, `#5067` — one-shot. |

### 2.6 Сценовые игровые эффекты

| Элемент | Normal / Minimalist | Классификация | Причина / ссылка |
|---|---|---|---|
| Eraser orb `#2063 → EraserEffect #50 → Primitive #51` | N шаг 39, M шаг 14; `HasEraser? \|\| Ninja?`, `gTimer>=0` | **кандидат** (маркер `#2063`) / ограничение capture | Один объект в цикле по орбам; Primitive; порядок после плиток. |
| Eraser undo hints `#254 → #235` | через `RenderCommon #155` при `ShowPuzzle?` | **кандидат** / ограничение capture | Primitive #236; `SUTR=1, ZBUF=1`; не входит в `#2063`. |
| Tile numbers `#2143` | N шаг 38, M отсутствует; `#4519` пуст | **отсутствует** | `#4521` — сирота; не индикатор над машиной. |
| HitCrosses `#2170 → HitCrosses #2` | N/M через `#528` после bloom/radial; в начале `Z - Buffer Clear #142` | **кандидат** отдельным маршрутом; **ограничение** как поздняя точка для других объектов | `#14/#115` Primitive; `Z Clear` уничтожает depth предыдущих объектов; захват ограничен. |
| Score multiplier `#1415 → QBO #118` | N шаг 44 (до колец), M шаг 19 (после колец); `MAX(multiplier)>1` | **кандидат** (маркер `#1415` общий; порядок различается) | ObjectData-цифры `#157/#160–166`; 9 мешей, нужна проверка буферов. |
| CopyPasteBuffer `#6972 → #1` | N шаг 36 (после тяги, до плиток); M шаг 17 (после стрелок, перед кольцами) | **кандидат** (маркер `#6972` общий; порядок различается) | Обычные блоки: `#51 → #39 → #4368` (другой object, та же геометрия); powerup `#391/#18` — Primitive; `capture_mesh` для `#51/#4368` не заявлен. |
| Hit flash bar / CarHitBlurBar, Buffer indicator, Background score | родители отсутствуют/сироты | **отсутствует** | `#1936/#3534`, `#1432`, `#3894` не достижимы; единственная живая hit-реакция — HitCrosses. |
| 3D-индикаторы над машиной / вспышки | отдельных живых draw не найдено | **отсутствует в текущем графе** | `TileNumbers` пуст; `CarHitBlurBar`/`BufferIndicator` — сироты; при появлении в игре потребуется новый разбор. |

## 3. Записи маршрутов

### 3.1 Основное полотно дороги

- **Элемент и пресет.** `Render_IndustrialTunnel #7477 ZZRoadSurfaceWhite`; Normal
  шаг 31/49, Minimalist шаг 9/21; оба пресета.
- **Объект / поверхность / геометрия.** `Render/Render_IndustrialTunnel.cgr`
  (`3CA58A79-2386-414A-8063-E3AACD20DAA6`): `#7477 3D Object` (`10C20C0A-…`),
  `#7485 Surface` (`3237CF29-…`, `SUTR=1`, `SUSB/SUDB=5/6`, `ZBUF=0`,
  `ZBWR=1`, `ZBI2=0`), `#7480 Material`, `#5674 Texture WhiteSquare64.jpg`.
  Геометрия — `#2073 ChannelSwitch` по `StartGroup::Detail`: `#2071 Tune_Wall`
  (400 строк), `#2132 Tune_Wall` (1500), `#181 RoadSurface` (2300);
  тип `Tune_Wall` `8E29E1D5-…`.
- **Путь и маркеры.** `#523 Do_RenderRoad` → `#6240 If XX_WindowState::RoadVisible?`
  → `#144 Do_RenderRoadSurface` → `#184` → `#158 Lvl7_ExtruderRoadSurface`
  → `#216/#7477`. Область захвата — `#144` (маркер `road_surface_scope`);
  обязательный маркер — `road_surface_scope`; назначение — выход `#523`.
  Область не пересекается с трафиком/отражением/radial/bloom; прямой
  `#5067` и bloom-дубликат `#7516` в неё не входят.
- **Назначение и глубина.** Выход `#523` — первая граница после полотна в
  обоих пресетах. `#523 → #144` не содержит Z clear/смены RT; поверхность
  дороги запрашивает Z-тест и Z-запись (`ZBUF=0,ZBWR=1`). В `#523`-выходе
  ещё не нарисованы игрок, тяга, CopyPasteBuffer, плитки и bloom. Глубина
  дороги доступна для Z-теста; последующий bloom (`#2142`, Normal) делает
  Z clear уже после назначения. В Minimalist после `#523` идут борта,
  игрок, плитки и CopyPasteBuffer; Z clear в обычном мире нет.
- **Режимы.** Только overlay (`on_postprocess` + свои вершины/шейдеры).
  `.meshes` пуст: `Tune_Wall` — процедурная геометрия с `UpdateBuffer`
  (IDA: `CallChannel` RVA `0x3120` вызывает `UpdateBuffer` RVA `0x32F0` и
  затем базовый `StreamVertexData`), не подтверждённый стабильный поток;
  `capture_mesh`/`replace`/`draw_captured` для дороги не заявляются.
- **Команды.** `cgrpy query dec Render_IndustrialTunnel 523 --depth 8`;
  `… 144 --depth 4`; `… 6240 --depth 2`; `cgrpy render chain Render_IndustrialTunnel 7477`;
  `cgrpy query parents Render_IndustrialTunnel 523 144 6240`;
  `cgrpy query dec Render_IndustrialTunnel 2073 --depth 2`.
  Полный разбор — [lua-dx-re-report.md §11.12](lua-dx-re-report.md#1112-маршруты-дороги-разметки-бортов-и-плиток).
- **Проба/лог.** Проба `dx_api10_object_routes_probe`: жёлтый маркер слева
  внизу; `DX object routes: Road surface callback on Render_IndustrialTunnel.cgr #<Tune_Wall>, render_pass=unknown`.
  Владелец ещё не проверял.

### 3.2 Разметка дороги

- **Элемент и пресет.** Пять `IT_LaneLine*`; Normal шаг 20/49, Minimalist
  шаг 4/21; 4-полосный режим добавляет `#1353` в обоих пресетах.
- **Объекты / поверхности.**
  - `#1240 IT_LaneLine1` → `#1280 Surface` (`SUTR=0`, `5/6`, `ZBUF=0/ZBWR=1`) → switch `#2098` (`#2097/#1252`).
  - `#7486 IT_LaneLineLeft` → `#7487` (`SUTR=0`, `2/2`) → switch `#2102` (`#2101/#5118`).
  - `#1353 IT_LaneLine3` (4 lanes) → `#1393` (`SUTR=1`, `5/6`) → switch `#2106` (`#2105/#1365`).
  - `#1191 IT_LaneLine3` → `#1231` (`SUTR=1`, `5/6`) → switch `#2110` (`#2109/#1203`).
  - `#1036 IT_LaneLine4` → `#1081` (`SUTR=0`, `5/6`) → switch `#2114` (`#2113/#1049`).
  Все объекты — `3D Object` `10C20C0A-…`, геометрия — `Tune_Wall`
  `8E29E1D5-…`; все поверхности пишут Z (`ZBUF=0/ZBWR=1`).
- **Путь и маркеры.** `#1027 Do_LaneLines` (дочерние `#1232/#5082/#1401/#1183/#1028`)
  → `#1240 → #7486 → [#1353 при NumLanes==4] → #1191 → #1036`.
  Область захвата и назначение — сам `#1027` (`lane_lines_scope`), обязательный
  маркер — `lane_lines_scope`; выход в родителя `#905`/`#7357` даёт `world`.
- **Назначение и глубина.** Выход `#1027` сразу после всей разметки и до
  powerups/трафика/дороги/игрока. В Normal к этому моменту уже был Z-clear
  на шаге 15 и нарисованы setpieces, боссы и прочие объекты до разметки;
  дороги и бортов ещё нет. В Minimalist глубина содержит только разметку
  после стартового clear. Эффект разделяет
  штатную судьбу разметки: поздняя дорога/трафик/игрок могут его закрыть.
  В `#1027` Z clear нет; следующий clear в Normal — шаг 48 bloom, в
  Minimalist — только опциональное зеркало в конце.
- **Режимы.** Только overlay; `.meshes` пуст (Tune_Wall). `SUTR=1` у
  `#1191/#1353` означает transparent-pass, но это не меняет захват.
- **Команды.** `cgrpy query dec Render_IndustrialTunnel 1027 --depth 5`;
  `cgrpy query dec Render_IndustrialTunnel 1027 --depth 2`;
  `cgrpy query parents Render_IndustrialTunnel 1027`;
  `cgrpy query value SpecialPurpose NumLanes`; `cgrpy render chain … 1240/7486/1191/1353/1036`.
- **Проба/лог.** Голубой маркер; `DX object routes: Lane lines callback on Render_IndustrialTunnel.cgr #<Tune_Wall>, render_pass=unknown`.
  Владелец ещё не проверял.

### 3.3 Борта/обочины

- **Элемент и пресет.** `SolidPipe_Rail #5713`, `SolidPipe #6423`; Normal
  шаг 23/49 (до трафика/дороги), Minimalist шаг 10/21 (после дороги); оба
  под `XX_WindowState::RoadVisible?`.
- **Объекты / поверхности.** Цепочка `#967 Do_ShoulderLines → #6239 If →
  #969 Do_RoadEdges → #524 → #6405 WhiteSkin → #5693 Do_WhiteSkinBorder →
  #5713/#6423`. Port 2 объектов — `ChannelSwitch` по `WhiteBackground?`:
  `#5713`: `#6383` → `#6377`/`#5714`; `#6423`: `#6977` → `#6976`/`#6424`.
  Все поверхности opaque (`SUTR=0`, blend 2/2 неактивен), `ZBUF=0,ZBWR=1`
  (у `#5714/#6424` `ZBI2=-0.0`), материал `#5728`, текстуры `#6387/#6390`.
  Геометрия — Tune_Wall: для `#5713` switch `#7385` → при Detail 0/1/2
  `#5711/#5708/#5734`, при `MinimalDetail?` — `#7436` (200 строк, RowSize 2);
  для `#6423` `#7421` → `#6421/#6418/#6445` или `#7420`. Все — `8E29E1D5-…`.
- **Путь и маркеры.** Область и назначение — `#967` (`shoulder_lines_scope`),
  обязательный маркер — он же; выход в `#905`/`#7357` даёт `world`.
- **Назначение и глубина.** В Normal выход `#967` находится до трафика,
  отражения, дороги, игрока; в Minimalist — после дороги, до игрока/плиток.
  Поэтому глубина в точке различается по пресетам (в Normal нет дороги, в
  Minimalist есть), а эффект стоит ровно на месте штатных бортов; поздние
  объекты перекрывают его штатно. Z clear внутри `#967` нет.
- **Режимы.** Только overlay; `.meshes` пуст (Tune_Wall).
- **Команды.** `cgrpy query dec Render_IndustrialTunnel 967 --depth 7`;
  `cgrpy query parents Render_IndustrialTunnel 967`;
  `cgrpy query dec Render_IndustrialTunnel 5705 6416 7385 7421 --depth 2`.
- **Проба/лог.** Пурпурный маркер; `DX object routes: Shoulder lines callback on Render_IndustrialTunnel.cgr #<Tune_Wall>, render_pass=unknown`.
  Владелец ещё не проверял.

### 3.4 Машина игрока — все модели

- **Элемент и пресет.** Все 16 ветвей `PlayerCar.cgr #154 Do_Render`
  (`PlayerCarType` 0–15) и Portal Mode (`PlayerCar_Sword::Do_RenderPG #397`)
  в Normal и Minimalist. 14 моделей достижимы через `PlayerVehicleType`
  (`#135`): Rocket2, Beatmobile, Ovol, Sword, Rocket, DragWarp, Sword2,
  Sword3, Ovol2, Boomer, Vegas, Boomer2, RocketPro, EraserElite; Skinny
  (`PCT1`) в `#135` не отображается ни из одного PVT 0–18, а `PCT3`
  (`Do_RenderPlayerSlug`) отсутствует в графе. Полная таблица объектов,
  поверхностей, FVF и прозрачности — §2.3.
- **Объект / поверхность / геометрия.** Все главные корпуса — обычные
  `3D Object` с `3D ObjectData`, кроме Beatmobile (2 корпусных объекта с
  `Tune_Thruster`) и внутренних `Tune_Thruster` у Boomer/Boomer2. У 14
  объектовых моделей `VRFL=0x312` (`XYZ|NORMAL|TEX3`, stride 48, `POTY=4`,
  INDEX16); у Skinny и 3 объектов Portal Mode — `0x112` (`XYZ|NORMAL|TEX1`,
  stride 32). Прозрачные поверхности (`SUTR=1`) есть только у Boomer (21
  вхождение), Boomer2 (15) и Beatmobile (7); остальные модели opaque.
  `useClone?` удваивает draw Boomer/Boomer2/Beatmobile (те же объекты).
- **Путь.** `XX_StartHere #45 → … → Render_IndustrialTunnel #1`
  (`#7358` выбирает `#1320 → #905` Normal или `#7357 → #7360` Minimalist)
  → `#519 import → RenderCommon #1 Do_RenderPlayer → #484 → #273 → #5675 →
  #5973 → #5882 → PlayerCar #154 → #3/#188 → выбранный entry`.
  `#188` при `isMechMode != 0` возвращает 2 → Beatmobile; при `PortalMode?`
  `#154` вызывает `Do_RenderPG` вместо switch; при
  `Freeride? && FreerideType==1` `#154` пропускается. Для всех моделей
  отражение (`#5`) и radial (`#1` в `PlayerCar`) — отдельные switch-entries
  (`Do_RenderReflection*`, `Do_RenderForRadialBlur*`), не входящие в
  `#RenderCommon #1`. Меню `VehicleSelector_RenderVehicle` импортирует те же
  `Do_Render` (для Boomer/Boomer2 — `Do_RenderSolo`), но без `player_scope`.
- **Маркеры и назначение.** Отдельного маркера модели нет: захват —
  `world | player_scope` (`g_player_marker`, существующий `RenderCommon #1`),
  обязательный маркер — `player_scope`. Исключения —
  `k_world_stage_exclusions`: traffic, traffic_reflection, radial,
  player_reflection, bloom. Назначение — выход `RenderCommon #1`: после всей
  модели и до `#4759 Do_Thrusters`, CopyPasteBuffer, плиток и tile numbers.
  В Minimalist CopyPasteBuffer идёт после плиток/стрелок, но всё равно после
  `#1`; в Normal — сразу после тяги. Выход `#4759` отвергнут: после
  прозрачной тяги и хуже по порядку.
- **Режимы.** Только overlay; `.meshes` пуст. `capture_mesh`/`replace` не
  заявляются: `0x312`/48 и `Tune_Thruster` не подходят под текущий контракт
  `0x112`/32; у Skinny и Portal Mode FVF `0x112` совпадает, но VB/IB,
  usage/содержимое и replay не проверялись. `on_postprocess` получает и
  transparent-pass Boomer/Boomer2/Beatmobile; модель/деталь выбирается через
  `state:geometry()`. Отражение, radial, bloom и меню исключены scope-ами.
- **Команды.** `cgrpy query dec PlayerCar 154 --depth 4`;
  `cgrpy query dec PlayerCar 188 135 --depth 2`;
  `cgrpy query value PlayerCar 127 131 128 129 130 136 124 169 126 134 173 171 132 172 137 133 125`;
  `cgrpy query dec RenderCommon 1 --depth 6`;
  `cgrpy query dec PlayerCar_EraserElite 74 --depth 3`;
  `cgrpy query parents Render_IndustrialTunnel 519`;
  `cgrpy query dec Render_IndustrialTunnel 6949 3907 1600 --depth 2`;
  `cgrpy query dec RenderCommon 3446 --depth 3`; Python-обход
  `walk_entry` по 16 entry-импортам и `Do_RenderPG` (см. §4.1).
- **Проба/лог.** Зелёный маркер; `DX object routes: Player car main hull callback on <группа модели>.cgr #<geometry>, render_pass=unknown`.
  Проба подписана на главный корпус каждой из 15 групп моделей, на оба
  корпусных объекта Beatmobile (`RenderCommon #4724/#5101`) и на объекты
  Portal Mode (`PlayerCar_Sword #357/#566/#616`), поэтому работает при
  выборе любой машины. Владелец ещё не проверял.

### 3.5 Решётка плиток и transition blocks

- **Элемент и пресет.** `#1920 Do_RenderPuzzleBlocks`; Normal шаг 37/49
  (после CopyPasteBuffer и тяги), Minimalist шаг 13/21 (после тяги, до
  CopyPasteBuffer); оба пресета, основная ветка мира.
- **Объекты / поверхности.** Внутри `#520 → RenderCommon #2 → #155 → #1322`
  четыре batch-объекта в порядке `#3573 TileIcon_TuneForest1`,
  `#3692 TileIcon_TuneForest3`, `#3970 TileIcon_TuneForest2`,
  `#4141 TileIcon_TuneForest4`; поверхности `#3600/#3802/#3973/#4144`
  (`SUTR=1`, `5/6`, `ZBUF=0,ZBWR=1,ZBI2=-0.0`), `Tune_Forest`
  `#3691/#3905/#4076/#4247` (64 верт./96 индексов, `VRFL=0x142`, stride 24,
  `XYZ|DIFFUSE|TEX1`, 16 спрайтов; VB переписывается `D3DLOCK_DISCARD`).
  Внутри `#1920` также `#1923 → RenderCommon #3528 → #177 → #2608
  zzTransitionBlockOutline → #2609 → #4368` (opaque, `ZBUF=0,ZBWR=1`).
  Условия: `NotFlashVideo? && !Freeride?` (`#2`), `ShowPuzzle?` (`#155`);
  4 полосы меняют только `FetchBlockMotion_BlockID`; LOD-веток нет.
- **Путь и маркеры.** Область захвата и назначение — сам `#1920`
  (`puzzle_blocks_scope`), обязательный маркер — он же; выход в
  `#905`/`#7357` даёт `world`. Normal bloom pre-pass рисует те же объекты
  (`#3527/#1637`) вне `#1920` и в область не входит. Прямые вызовы
  objects hook не путаются: без scope у них `route = k_no_route`.
- **Назначение и глубина.** Выход `#1920` — первая общая граница после
  плиток и transition blocks в обоих пресетах. `Z Clear` внутри `#1920` нет;
  плитки и transition outline пишут Z, поэтому Z-тест видит их глубину.
  Поздние draw (Normal: eraser, clouds, arrows, score, rings, bloom с Z clear
  на шаге 48; Minimalist: eraser, ninja, arrows, CopyPasteBuffer, rings,
  score, screen-space) перекрывают эффект штатно. В Normal `#2142` может
  очистить Z после назначения — эффект не должен рассчитывать на глубину
  после него.
- **Режимы.** Только overlay; `.meshes` пуст. `Tune_Forest` — процедурная
  динамическая геометрия без `NORMAL`; `capture_mesh`/`replace` не
  заявляются. Transition `#4368` — тот же mesh, что трафик, но другой
  object `#2608`/`#2609`; пара в `meshes` не заявлена.
- **Команды.** `cgrpy query dec Render_IndustrialTunnel 1920 --depth 3`;
  `cgrpy query parents Render_IndustrialTunnel 1920`;
  `cgrpy query dec RenderCommon 2 155 1322 --depth 3`;
  `cgrpy query dec RenderCommon 3528 177 --depth 3`;
  `cgrpy query dec RenderCommon 4519 4521 --depth 2`;
  Python-проверка `Mesh.from_channel`, `VRFL/VRCO/POCO/POTY` для
  `#3691/#3905/#4076/#4247` и Surface flags.
- **Проба/лог.** Оранжевый маркер; `DX object routes: Puzzle tile grid callback on RenderCommon.cgr #3691` (или #3905/#4076/#4247), `render_pass=unknown`.
  Владелец ещё не проверял.

## 4. Доказательства и границы

### 4.1 CGR и ветви

- Подробные CGR-выписки с точными индексами, GUID, порядком вызовов и
  командами воспроизведения: `Temp/routes-research/road-evidence.md`,
  `player-evidence.md`, `tiles-evidence.md`, `other-coverage.md`, а также
  `enumerate_playercars.py` / `playercars.json` для обхода всех 16 ветвей
  `PlayerCarType` (локальные рабочие материалы; в коммит не входят). Сжатые
  проверяемые факты — [lua-dx-re-report.md §11.12](lua-dx-re-report.md#1112-маршруты-дороги-разметки-бортов-и-плиток)
  и [§11.13](lua-dx-re-report.md#1113-все-16-ветвей-playercar-и-portal-mode).
- Ключевые подтверждения: `#523/#144/#6240`, `#1027`, `#967` имеют только
  родителей из `#905`/`#7357` и входят в оба пресета; `#1920` вызывается
  безусловно из `#905`/`#7357`; все 16 ветвей `PlayerCar #154` (включая
  `Do_RenderPG`) исполняются только внутри `RenderCommon #1`, а их отражение
  и radial — отдельными switch-entries `#5/#1`. Обход 16 entry-импортов
  подтвердил: у 14 PVT-достижимых моделей 156 уникальных `3D Object` (170
  вхождений с общими 7 `Tune_Thruster`), 253 уникальных `Surface` (274
  вхождения); Portal Mode добавляет 3 объекта/31 поверхность.
- Для `#1920` важное предупреждение: импорт `#1923` ведёт к
  `RenderCommon #3528` (wrapper `Do_RenderTransitionBlocks`), а не к `#177`;
  `#520` — к `#2`, а не к `#155`. Это следует из структуры wrapper/parent и
  `CHIT=1`; семантика `CHIT` не документирована, поэтому это сильный
  статический вывод, но не native-трасса. Маркер маршрута стоит на
  `#1920` и не зависит от выбора между `#2/#155` и `#3528/#177`.
- Ловушки, которые не входят в маршруты: bloom pre-pass (`#7516` для дороги,
  `#3527/#1637` для плиток), прямой `#5067` (OneTime), отражения/radial,
  меню (`VehicleSelector_RenderVehicle` вызывает те же `Do_Render`, но без
  `player_scope`). Все они проверяются отрицательными примерами в стратегии и
  должны быть подтверждены live-логом/пробой.
- Отдельно проверено по веткам: `PlayerCarType=1` (Skinny) не достигается
  `#135` ни из одного `PlayerVehicleType` 0–18, `PlayerCarType=3` ссылается на
  отсутствующий `RenderCommon::Do_RenderPlayerSlug`; `isMechMode` даёт PCT2
  (Beatmobile), `PortalMode?` — `PlayerCar_Sword::Do_RenderPG`,
  `useClone?` дублирует draw Boomer/Boomer2/Beatmobile. Расхождение с
  `reversing-journal-gameplay.md` (там для PVT0 указана Rocket2): граф
  `#135 → #195 → #0 → #3` даёт PVT0 → PCT9 → `PlayerCar_Sword3`; это
  статический вывод, нужный для таблицы, сама запись журнала не менялась.

### 4.2 Устройство, RT/depth

- В текущих документах есть живые пробы только для трафика и pre-HUD:
  `§11.10` — 138 выборок (блок/отражение/дорога/pre-HUD) с RT
  `0x1c6d9320` (`A8R8G8B8`), depth `0x1c6d91e0` (`D24S8`), `2560×1369`,
  viewport `0,0 2560×1369`, без MSAA; `§11.4/11.5` — Pointman Elite/Sword2
  (main/radial/reflection) с теми же указателями RT/depth и viewport;
  player main draw и pre-HUD совпадают.
- Для новых маршрутов фактические RT/depth/viewport в точке возврата
  `#1027/#967/#523/#1920/#1` **не снимались**. Статически в графе между
  исходным draw и точкой возврата нет смены RT/Z-clear; `queue_postprocess`
  и `dispatch_postprocess` в любом случае сверяют color RT, depth, viewport и
  диапазон Z (`MinZ/MaxZ`) и сбрасывают очередь с предупреждением при
  несовпадении. Отсутствие смены — ожидание, а не измерение.
- Z-тест в `on_postprocess` (ZENABLE=1, ZFUNC=LESSEQUAL, ZWRITE=0)
  использует глубину сцены в точке назначения. Для дороги/плиток/бортов
  статические флаги поверхностей (`ZBUF=0,ZBWR=1`) говорят, что их глубина
  уже записана; для точной проверки нужны проба с ближним перекрытием и
  дальней видимой частью.

### 4.3 Буферы и `capture_mesh`

- Единственная подтверждённая пары — `RenderCommon #4339 / #4368`:
  `XYZ|NORMAL|TEX1`, `INDEX16`, BaseVertexIndex=0, DEFAULT/без DYNAMIC,
  `GetDesc` после дороги, RGBA двух блоков и replay приняты в игре 23.12.
  `k_traffic_meshes` не менялся.
- Все новые маршруты имеют `meshes = {}`. `Tune_Wall` (`#2071/#2132/#181`
  и др.), `Tune_Forest` (`#3691/#3905/#4076/#4247`) и `Tune_Thruster`
  (`#520/#676`, в том числе корпус Beatmobile) — процедурные наследники
  `ObjectData`; их `UpdateBuffer`/`CallChannel` перестраивают геометрию; у
  `Tune_Forest` `VRFL=0x142` (DIFFUSE вместо NORMAL), stride 24 и
  `D3DLOCK_DISCARD`; у Tune_Wall/Tune_Thruster нет подтверждённого стабильного
  потока. 14 PVT-достижимых моделей — `0x312`/48; Skinny и 3 объекта Portal
  Mode имеют `0x112`, но VB/IB/usage/содержимое не проверялись. Ни одна из
  этих пар не может быть заявлена для `capture_mesh`/`replace` без отдельного
  контракта и проверки содержимого.
- IDA-проверка `TuneWall.dll` (копия `Temp/routes-research/TuneWall.dll`,
  SHA-256 `431C6A3FB48B05460FC81E407E05100A9E38E287FBF4C88A99E0DB0FAA0A79AD`
  совпадает с `Audiosurf_Steam`): `Aco_Tune_Wall::CallChannel` RVA `0x3120`
  вызывает `UpdateBuffer` RVA `0x32F0` через слот `[78]` (`+0x138`),
  `InitializeBaseClassBuffers` `0x2320` через `[79]` (`+0x13c`) и базовый
  `StreamVertexData` через слот `[22]` (`+0x58`); `UpdateBuffer` строит
  вершины/индексы из child-портов. Исходная база IDA не изменялась;
  использована временная копия. CgrPy-разбор `TuneWall`/Tune_Forest — в
  отчётах.

### 4.4 Почему выбранные точки назначения

- Выход `#523` следует сразу после полотна. Диспетчер выполняет очередь
  дороги, затем очередь трафика. Отложенный прозрачный блок смешивается с
  готовым цветом дороги. Общий лимит очередей составляет 256 draw.
- Разметка: выход `#1027` — сразу после всех пяти объектов, до трафика и
  дороги; в Normal и Minimalist это одна и та же точка по смыслу, хотя
  префикс глубины различается.
- Борта: выход `#967` — сразу после обоих объектов; порядок относительно
  дороги противоположен в пресетах, это явно зафиксировано в таблице.
- Машина игрока (все модели): выход `#1` — после всей модели, до
  тяги/CopyPasteBuffer/плиток; `#4759` отвергнут как более поздняя точка
  после прозрачной тяги.
- Плитки: выход `#1920` — сразу после 4 tile объектов и transition blocks,
  до tile numbers (пустых)/eraser/прочих; bloom pre-pass вне области.

## 5. Проверки, сборка, проба

### 5.1 Офлайн-проверки

- **`d3dtest`** (новый `check_postprocess_routes`):
  `postprocess_route_count() == 6`; выбор маршрутов вне мира и в
  world/lane/shoulder/road/puzzle/player; отсутствие выбора игрока в
  radial/player-reflection/bloom и трафика в reflection; порядок возврата и
  раздельные очереди (lane → shoulder → puzzle → выход #523 [road → traffic] → player);
  вложенный мир не выполняет внешнюю road-очередь; `render_pass()` в
  `on_postprocess` остаётся `"unknown"`, `geometry()` непустой; прежние
  проверки трафика/маски/материалов/Reset проходят. Проверка выбора игрока
  теперь не требует Eraser-маркера: `RenderCommon #1` сам выбирает общий
  player-маршрут. Результат:
  `PASS: object and mask hooks, atomic materials, live transforms, fallbacks and failed Reset`
  (exit 0).
- **`ljtest`**: пересобран с `luajit.lib` из нового x86 Release,
  `PASS (0 failure(s))` (exit 0), в том числе проверки postprocess-контракта
  Lua API. Дополнительно `d3dtargettest` и `shadertest` — PASS.
- **Сборка.** x86 Release (`CMake preset x86-release`, Ninja, MSVC,
  `/O2 /MD`):
  `C:/Users/Unchp/source/repos/Audiosurf-Tweaker-Builds/LuaDx/api10-object-routes/bin/TweakerPlugin.dll`
  (9 454 592 байта), SHA-256
  `E6A3ECDBE31DCB15627A2CD6E4E659D4BB3117033087288A1FC85A9337716049`.
  В `TweakerPlugin/build` не собиралось; дерево сборки соседнее.
- **Lua-проба.** Исходник:
  `TweakerPlugin/harness/projects/dev/dx_api10_object_routes_probe/src/main.lua`.
  `twllink --project … --out TweakerPlugin/harness/scripts/dev/dx_api10_object_routes_probe.lua`
  прошёл. В `minilua` с подставным Lua API проверены переключение экранного
  маркера на полосы, запрос матриц исходного draw, пропуск повторной
  отрисовки в том же кадре и проверка границы таблицы колец.
  Вершинный шейдер полос скомпилирован `fxc /T vs_3_0`.
  Бандл и карта установлены в Steam с проверкой SHA-256
  `0AE42917B2AB9B030036FE5FAB8C95F17B566468461AEFCB45430EBC612FEEBD`
  и `E66AE36E323D12CB77EEC01953215476DA07A4B2F691CAA86B71228228B4BB17`.

### Первый игровой прогон 23 декабря

Хэш установленной DLL совпал с указанным выше. В логе
`scripts-2026-12-23_13-29-21.log` на кадре 68802 сработали все пять маршрутов.
Геометрия полотна — `Render_IndustrialTunnel #181`, разметки — `#1252`,
бортов — `#5734`, корпуса Eraser Elite — `PlayerCar_EraserElite #738`,
решётки — `RenderCommon #3691`. Каждый callback сообщил `render_pass=unknown`.
Лог не содержит ошибок пробы.

Скриншот подтверждает экранные маркеры. Слева направо они обозначают полотно
(жёлтый), разметку (голубой), борта (пурпурный), корпус (зелёный) и решётку
(оранжевый). Маркеры имеют фиксированные координаты и рисуются на выходе из
своих веток. Более поздние проходы могут их перекрыть. По этим маркерам
можно подтвердить вызов, а для оценки глубины нужны полосы на полотне.

При включении **Road depth stripes** полосы заменяют жёлтый маркер дороги.
По наблюдению владельца они совпадают с полотном, кроме мёртвых петель.
Диагностические полосы строятся с поправкой по мировой оси Y и без крена
кольца, поэтому на петлях расходятся с профилем. В этом заезде
`Traffic Material Probe` был выключен до первого вызова маршрутов.

### Проверка композиции дороги и трафика 23 декабря

Владелец подтвердил, что штатный блок перекрывает **Road depth stripes**.
После включения прозрачности полосы видны через блок и визуально корректно
смешиваются с его цветом. В том же логе `scripts-2026-12-23_13-29-21.log`
`Traffic Material Probe` включён на кадре 162436. На кадре 181727
зафиксирован успешный перенос draw `#4368` с исходным RGB
`0.80/0.16/0.15`. Установленная DLL совпала по SHA-256 со сборкой,
указанной в §5.1. Сообщений о сбое позднего draw, несовпадении целей
или переполнении очереди в логе нет.

### 5.2 Сценарий игрового теста (владелец)

1. Установить собранную DLL в `engine/channels/TweakerPlugin.dll`.
   Включить `Direct3D API 10 Object Routes Probe` и одобрить Direct3D.
2. Выбрать **Eraser Elite**, Normal, `PostProcessorID=0`; дождаться
   компиляции шейдеров и старта заезда. Ожидается ряд из пяти цветных
   прямоугольников внизу экрана: жёлтый (дорога), голубой (разметка),
   пурпурный (борта), зелёный (машина игрока), оранжевый (плитки). В логе
   `scripts-*.log` — по строке `DX object routes: <route> callback on <group> #<index>, render_pass=unknown`
   на маршрут (первый callback каждого).
3. Проверить по очереди переключатели: выключение маршрута убирает его
   прямоугольник; включение возвращает. При выключенном/неактивном
   маршруте нет строки/прямоугольника. Отдельно убедиться, что в меню
   выбора машины и в превью нет ни одного маркера/строки, а отражение игрока
   и трафика не даёт callback на модели/`#4339` (трафик проверять старым
   `dx_api10_traffic_material_probe`).
4. Для машины игрока: включать зелёный переключатель и по очереди выбрать
   все доступные машины — Rocket2 (PVT 6/7/13), Ovol (3), Sword (5/15),
   Rocket (17), DragWarp (2), Sword2 (10), Sword3 (0), Ovol2 (16), Boomer (9),
   Vegas (4), Boomer2 (1/14), RocketPro (11), EraserElite (12), Beatmobile
   (Freeride, PVT8, или mech-режим), Portal Mode. На каждой выбранной модели
   зелёный маркер и строка `Player car main hull callback on <модель>.cgr`
   должны появляться без ручной подписки на конкретную группу; для Skinny
   (PCT1 в `#135` не отображается) появления не ожидается. На Boomer/Boomer2
   с `useClone?` и в Portal Mode проверить, что маркер не пропадает; на
   Boomer/Boomer2/Beatmobile — что callback приходит и на прозрачные панели
   (отдельного визуального различия у пробы нет; смотреть `state:geometry()`
   в логе/расширенном фильтре). При отражении/radial/bloom маршрут не
   должен срабатывать сверх обычной модели.
5. Для дороги: заехать на участок с видимой трассой, сравнить включение
   дорожного маркера и проверить, что он не появляется на отражении/в
   bloom-pre-pass. Для разметки и бортов: проверить Normal и Minimalist
   (переключение пресета), 4 полосы (если доступно), видимую разметку,
   белый фон/пастель. Для плиток: Normal/Minimalist, 3 и 4 полосы,
   `ShowPuzzle` выкл., Freeride.
6. На пологом участке с трафиком включить **Road depth stripes**. Пурпурные
   полосы строятся вдоль хребта трассы из `Highway::Rings: Pos` и
   `Player::CurrentPlayerRing` и используют матрицы исходного draw дороги.
   Штатный непрозрачный блок должен закрывать полосы позади себя. Затем
   включить **Translucent captured blocks** в `dx_api10_traffic_material_probe`
   и сравнить при opacity 0.5. Полосы должны просвечивать через блок с
   учётом его цвета. Переключение **Road depth stripes** позволяет сравнить
   с обычным фоном. Повторить в Normal и Minimalist, после Alt-Tab и
   перехода в полноэкранный режим. На поворотах и кренах полосы
   приближают профиль полотна, поэтому сравнивать лучше на прямой.
7. Зафиксировать: SHA DLL, SHA бандла, пресет, разрешение, режим окна,
   имена `scripts-*.log`, строки с `DX object routes`, какие маркеры видели,
   поведение при отражении/меню/исключениях.

### Диагностический повтор MainDeck Sword2

Цель пробы — проверить повтор исходного `DrawIndexedPrimitive` для
`PlayerCar_Sword2 #218 / #234` в той же позе. Проба запрашивает
`capture_mesh("overlay")` в основном проходе и вызывает `draw_captured()`
на выходе `RenderCommon #1`. При повторе используются сохранённые матрицы
и исходный FVF `XYZ | NORMAL | TEX3` со stride 48. Вершинный шейдер
слегка смещает clip-depth, чтобы наложение было различимо поверх штатной
поверхности. Повтор тестирует глубину сцены и сохраняет её содержимое.

[Исходник Lua](../../../../../TweakerPlugin/harness/projects/dev/dx_api10_main_deck_replay_probe/src/main.lua)
и [диагностический патч](../../../../../TweakerPlugin/harness/projects/dev/dx_api10_main_deck_replay_probe/native-replay.patch)
хранятся в приватном harness. Патч применяется только к копии исходников
под диагностическую DLL. Он разрешает для этой пары исходный TEX3 в
режиме overlay и проверяет stride, размеры VB/IB, INDEX16, DEFAULT и
отсутствие DYNAMIC. За эпоху устройства логируется первое успешное
снятие буферов. Штатный публичный список поддерживаемых мешей остаётся
в справочнике. История поз относится к следующей пробе.

Контроль файла `Actors/PlayerCar_Sword2.cgr #234` через CgrPy показывает
199 позиций и нормалей, по 199 пар координат в `VTD0–VTD2` и 1068 байт
`PODA` на 178 треугольников с индексами u16. Это проверка содержимого
CGR. Фактический VB/IB проверяется в диагностической сборке.

DLL x86 Release собрана в
`../Audiosurf-Tweaker-Builds/LuaDx/api10-main-deck-replay/build/bin/TweakerPlugin.dll`.
SHA-256 `297C4B48ADE59A3539179213CE564C92A1CBA57BC0BAB1B31C53E539DE3A275F`.
Прошли `d3dtest`, `d3dtargettest`, `shadertest` и Lua-проверка выбора
прохода, меша и переключателя на подставном API. Шейдеры скомпилированы
через `fxc`, бандл собран `twllink`.
В Steam-установку добавлены бандл и карта исходников с проверкой SHA-256.

В игре выбрать Pointman Elite (Sword2), включить **DX MainDeck Replay**
и сравнить переключатель **Tint the replayed MainDeck** на прямой и
повороте. Пурпурный цвет должен следовать только основному корпусу и
исчезать с выключением эффекта. После Alt-Tab или полноэкранного
перехода повтор должен снова появляться. В скриптовом логе проверить
`MainDeck overlay capture`, `MainDeck #234 replayed at its original pose`
и возможные HRESULT.

**Игровая приёмка 23 декабря.** Владелец подтвердил пурпурный MainDeck на
Pointman Elite, стабильную работу игры, переход в полноэкранный режим
и Alt-Tab. Хэш установленной DLL совпал с указанным выше. В логе
`scripts-2026-12-23_16-32-14.log` на кадре 13635 зафиксированы захват и
повтор. FVF составил `0x312`, stride 48, offset 0, 199 вершин,
178 треугольников, VB/IB usage `0x8/0x8` (`WRITEONLY`). Захват прошёл
проверки `INDEX16` и `D3DPOOL_DEFAULT`. Приёмка относится к повтору одной
поверхности в исходной позе в пределах кадра.

### Диагностический призрак MainDeck Sword2

Проба проверяет повтор `PlayerCar_Sword2 #218 / #234` в позе N тиков назад.
В `on_postprocess` диагностический метод `probe_captured_world(out)` копирует
16 значений World из точки фактического indexed draw в Lua-таблицу.
Шейдер воспроизводит эту позу со свежими View и Projection того же
кадра. Кольцо содержит 65 матриц на задержки от 1 до 64 тиков. Пропуск
кадра с захватом или вход в `busy` начинает накопление заново. VB/IB
по-прежнему используются и освобождаются в пределах текущего кадра.

Повтор сохраняет штатный MainDeck, тестирует глубину сцены и рисует
голубую полупрозрачную копию без записи глубины. Контрольный режим рисует
пурпурную копию в текущей позе с небольшим clip-depth bias из предыдущей
пробы. Лог фиксирует первый успешный контрольный повтор и первый повтор
с отличающейся позицией по компонентам World. Успешный HResult и запись в
лог подтверждают отправку команды. Положение и видимость проверяются в игре.

[Исходник Lua](../../../../../TweakerPlugin/harness/projects/dev/dx_api10_main_deck_ghost_probe/src/main.lua)
и [самодостаточный диагностический патч](../../../../../TweakerPlugin/harness/projects/dev/dx_api10_main_deck_ghost_probe/native-ghost.patch)
лежат в приватном harness. Сборка использует копию исходников. Метод
доступен только в диагностической DLL и проверяет активный scope и запрос
на захват. Решение о публичном контракте следует за игровой проверкой.

DLL x86 Release собрана в
`../Audiosurf-Tweaker-Builds/LuaDx/api10-main-deck-ghost/build/bin/TweakerPlugin.dll`.
SHA-256 `F79168C40DF7B42C18EF2A9572B18DE541ABC91EA37A63EF7D82AFEA224E5F05`.
Прошли `d3dtest`, `d3dtargettest`, `shadertest`, сборка HLSL обоих профилей
через `fxc` и сборка Lua через `twllink`. Lua-проверка с подставным API
покрыла задержку, обход кольца, контрольную позу, пропуск кадра, сброс
на `busy`, выключение пробы и запуск на DLL без диагностического метода.
В Steam добавлены новый бандл и карта исходников. DLL передана владельцу.

Для игровой проверки выключить **DX MainDeck Replay**, включить
**DX MainDeck Ghost** и выбрать Pointman Elite (Sword2). Сначала проверить
пурпурный контрольный повтор, затем выключить **Replay current pose (control)**,
оставить задержку в 12 тиков и несколько раз сменить полосу движения.
Голубая копия MainDeck должна повторять прежнюю траекторию. Если из-за
ракурса она скрывается под камерой, сократить задержку до 4–8 тиков.
Повторить после Alt-Tab, перехода в полноэкранный режим и старта нового заезда.

**Игровая приёмка 23 декабря.** При задержке в четыре тика призрак на
медленных участках повторяет движение корпуса. При большей задержке он
уходит назад по трассе и выпадает из поля зрения. Владелец отметил рывки
и изменение расстояния до корабля, по ощущениям связанные с музыкой.
Причина рывков отдельно не проверялась. Alt-Tab и полноэкранный режим
прошли штатно.

Хэш игровой DLL совпал с указанным выше. В логе
`scripts-2026-12-23_16-52-43.log` на кадре 12972 подтверждён повтор позы
12 тиков назад со смещением World `(-0.006, +0.359, -1.174)`. Кадр 26672
фиксирует новый захват буферов, кадр 28295 — контрольный повтор. Игровая
проверка подтверждает использование прошлой World со свежим мешем и
текущей камерой. `tw.frame` отсчитывает кадры движка. Задержка в этих
кадрах не задаёт постоянную дистанцию по трассе. Если эффекту нужен
стабильный отступ, позу можно выбирать в Lua по пройденному пути между
сохранёнными точками. Проверка плавности относится к дизайну эффекта.

### Диагностический захват полной модели Sword2

Проба расширяет overlay-захват с MainDeck на все десять `3D Object` в
`PlayerCar_Sword2 #357 → #356 → #225`. `#281` содержит две статические
поверхности, `#218` — MainDeck, FlareFins и Canopy, `#327` вызывает по
четыре детали левой и правой турбин через `#140` и `#217`. Суммарно
13 пар object/ObjectData, 3436 вершин и 2558 треугольников по CGR. У всех
13 ObjectData записаны `VRFL=0x312`, `POTY=4`, позиции, нормали, `VTD0–2`
и `PODA` с индексами u16. Проверено через CgrPy `query dec`, `render chain`
и чтение тегов `VRCO`/`POCO`/`VRFL`/`POTY` через `cgr.project.Group`.
Файл Sword2 в Steam совпадает с файлом исследовательской копии.

Lua подписывается на десять объектов. `on_geometry` запрашивает overlay
в основном проходе, `on_postprocess` повторяет отдельные indexed draw
в том же кадре. Поза хранится отдельно для каждого ObjectData, чтобы
сохранить анимацию деталей. Режим **Side-by-side control** использует
текущую позу и добавляет всем деталям одинаковый сдвиг по X в пространстве
камеры. Режим задержки берёт World каждой детали из одного прошлого кадра
с полным набором из 13 мешей. Буферы повторно используются в пределах
кадра. Полупрозрачный материал с подсветкой краёв тестирует глубину сцены
без записи глубины. Отдельный эффект тяги `RenderCommon #4759` и экранный
ореол шире силуэта в эту пробу не входят.

[Исходник Lua](../../../../../TweakerPlugin/harness/projects/dev/dx_api10_player_ghost_probe/src/main.lua)
и [самодостаточный патч диагностической DLL](../../../../../TweakerPlugin/harness/projects/dev/dx_api10_player_ghost_probe/native-ghost.patch)
лежат в приватном harness. DLL x86 Release собрана в
`../Audiosurf-Tweaker-Builds/LuaDx/api10-player-ghost/build/bin/TweakerPlugin.dll`.
SHA-256 `744E1AEEE55AE69E5B04D4950E054B238D7F9D36FF44CC553B47893A6835B12A`.
Прошли `d3dtest`, `d3dtargettest`, `shadertest`, два профиля `fxc` и
сборка `twllink`. Lua-проверка с подставным API покрыла 13 деталей,
раздельные матрицы при повторе, исключение отражения, дубликаты вызовов,
недоступную деталь и сброс истории. Новый бандл и карта добавлены в Steam.

В игре выключить старые пробы MainDeck, выбрать Pointman Elite и включить
**DX Sword2 Ghost**. В контрольном режиме проверять видимость статических
деталей, фонаря, плавников и обеих турбин. Счётчик должен показывать
`Captured 13/13 meshes, replayed 13/13`. Затем выключить контрольный режим
и проверить задержку 2–3 тика. В логе ожидаются строки
`Sword2 replay submitted 13/13 meshes` для обоих режимов. Повторить
контрольный режим после Alt-Tab и перехода в полноэкранный режим.

**Игровая приёмка 23 декабря.** Владелец подтвердил, что призрак
показывает полную модель Sword2 и повторяет движение корабля с заданной
задержкой. Поперечное положение ещё требует настройки на стороне Lua.
Лог `scripts-2026-12-23_17-11-07.log` фиксирует повтор всех 13 мешей
в контрольном режиме на кадре 9141 и с задержкой в один тик на кадре
36988. На кадрах 36470 и 63994 зафиксирован успешный захват в новых
эпохах устройства. Хэш DLL в игре совпал с указанным выше. Проверка
подтверждает захват и повтор всех деталей Sword2 в одном кадре.

### Перенос в API 10

Основная сборка допускает все 13 совместимых пар Sword2 в режиме `overlay`.
Список мешей хранится в маршруте игрока вместе с допустимым форматом
потока. Вариант `replace` остаётся доступен для `RenderCommon #4339 / #4368`.
Публичный `state:captured_world(out)` копирует World фактического indexed
draw в таблицу Lua. Он доступен из `on_postprocess` после успешного запроса
на захват от этого скрипта. Вызов принимает таблицу для повторного
использования и возвращает её вместе с HRESULT. VB/IB живут в очереди
текущего кадра, а скрипт может хранить матрицу сколько нужно. Порядок
отображения, позиционирование и материал призрака остаются в Lua.

[Справочник](../../../../scripting/api-reference.md#statecapture_meshmode--hresult)
содержит пары поддержанных каналов. [Публичный пример призрака](../../../../scripting/direct3d.md#replay-the-player-model-at-an-earlier-pose)
показывает повтор всего Sword2 с отложенной позой и отдельной матрицей
каждой детали. Номер API остаётся 10.

Основная DLL x86 Release собрана в
`../Audiosurf-Tweaker-Builds/LuaDx/api10-sword2/build/bin/TweakerPlugin.dll`.
SHA-256 `3F6984F4F0D7C1A2DF342DB5D4EF8F09ECE54514DCE05794FF6B1059131158E8`.
Прошли `d3dtest`, `d3dtargettest`, `shadertest`, `ljtest` и 25 проверок
согласованности справочника, описания API, LuaLS, AgentKit и поставляемых
скриптов. `twllink` пересобран, образец из руководства слинкован и оба
шейдера скомпилированы. Бандл `dx_api10_sword2_ghost_example.lua` и карта
установлены в Steam. Для проверки основной DLL нужно выключить
диагностические пробы и включить **Sword2 Ghost** у Pointman Elite.

### Захват модели по типу и формату буферов

Пары каналов Sword2 служили проверкой механизма. В основном проходе
игрока Lua теперь выбирает каналы через `object3d_ch`, а движок допускает
overlay для точного класса `3D ObjectData` при FVF `0x112`/32 или
`0x312`/48 и успешной проверке VB/IB. Базовый `StreamVertexData` лишь
привязывает готовые буферы. Проверка точного класса исключает
процедурные наследники, которые могут обновить тот же буфер раньше
повтора. Для замены штатного draw остаётся проверенная пара трафика.

Пример в публичном руководстве подписывается на все объекты Sword2 и
Rocket2. История разделена по группе и геометрии. Сборка x86 Release
`../Audiosurf-Tweaker-Builds/LuaDx/api10-player-meshes/build/bin/TweakerPlugin.dll`
имеет SHA-256 `B15A77A578EA75BA45055239C556B5FF365B40004EFA7233B0816383770DDCD5`.
Дополнительный офлайн-прогон проверил захват произвольно выбранного
обычного ObjectData в обоих поддерживаемых форматах, отказ для
процедурного канала, неподходящего stride и `replace` на маршруте игрока.
Обновлённый пример **Player Ghost** собран из публичного руководства и
установлен в Steam как `dx_api10_player_ghost_example.lua` с картой
исходников. Полноту Rocket2 нужно проверить в игре.

**Дрожание призрака.** По наблюдению владельца оно совпадает с вертикальным
покачиванием корабля. CgrPy `query dec Player Do_ManageHoverHeight`
показывает вклад `VisMusic::TotalSpectrumHit_Copy1` в коррекцию высоты.
В Sword2 `query value PlayerCar_Sword2 390` связывает высоту модели с
`RoadHeight` и `Player::HoverHeight`. `query value PlayerCar_Sword2 364`
показывает независимый вклад `VisMusic::TotalSpectrumHitThisFrame` в
вертикальный масштаб. Оба эффекта входят в `PlayerMotionParent #358` и
захваченную World. Причина видимого ускорения отдельно не измерялась.
Точный повтор сохраняет эту World. Для стабилизированного эффекта Lua
может выделить локальную позу каждой детали относительно родителя
и применить её к родителю со стабильной высотой и вертикальным
масштабом. В публичном примере описан подход, режим точной задержки
оставлен для проверки захвата.

**Приёмка перед Nightly.** Владелец прогнал обновлённый API 10 со своим
модом Chams и подтвердил готовность ветки к слиянию. Последний игровой
лог `scripts-2026-12-23_17-54-04.log` фиксирует применение материалов к
игроку, блокам и окружению, передачу Lua-данных и вызовы композиции
ореола после повторного включения обновлённого Chams. Проверка мода
не заменяет отдельный прогон полного Rocket2.

## 6. Ограничения и открытые пункты

- Доставка callback на пять маршрутов и композиция дороги с трафиком
  подтверждены в проверенном заезде. Полной live-трассы фактических
  RT/depth/viewport, записей Z, числа draw, всех LOD и моделей пока нет.
- Разметка и борта имеют раннюю/зависящую от пресета границу: для них
  эффект рисуется на месте штатного элемента и может быть закрыт поздними
  draw; для эффекта «поверх всего после дороги» их границы не подходят.
  Решение о таком эффекте — отдельное согласование.
- Захват заявлен для трафика `#4339/#4368` и совместимых обычных
  `3D ObjectData` в основном проходе игрока. Для `Tune_Wall`,
  `Tune_Forest`, `Tune_Thruster` и других процедурных типов сначала
  нужно проверить обновление буферов. Для динамической геометрии может
  потребоваться копирование. Игровая приёмка пока охватывает Sword2.
- Все 16 ветвей `PlayerCarType` и Portal Mode входят в общий player-маршрут;
  Skinny статически не выбирается из PVT, `PCT3` — мёртвая ветка. Отражение
  и radial всех моделей — отдельные switch-entries (кандидаты отдельных
  маршрутов); bloom рисует не модель, а `TuneCar_Shadow`; меню вызывает те же
  `Do_Render`/`Do_RenderSolo`, но вне `player_scope`. Внешняя тяга `#4759`
  (кроме встроенной в Boomer/Boomer2/Beatmobile) остаётся кандидатом.
- Для `#1920` разрешение дубликатов `#2/#155` и `#3528/#177` опирается на
  wrapper/parent и `CHIT=1`; native-подтверждение импорта — в live-трассе.
  Маркер на `#1920` устойчив к этому выбору, но реальные цели импорта нужно
  видеть в логе.
- Номера плиток, hit flash bar, buffer indicator и ряд других эффектов в
  текущем графе отсутствуют/сироты; если в игре они видны, их draw нужно
  искать заново (они не входят в описанные ветви).
- `PlayerVehicleType` 0 по графу ведёт в PCT9 `PlayerCar_Sword3`, тогда как
  в `reversing-journal-gameplay.md` для PVT0 указана Rocket2; расхождение
  журнала стоит перепроверить (маршрут от него не зависит).
- Глобальный MSAA, skybox, HUD, меню, устройство и многопроходный
  композитинг в объём не входили; для них нужен отдельный контракт.

## 7. Файлы для review

- `TweakerPlugin/src/lua/lua_d3d_pass.cxx` — маркеры и пять новых записей
  `k_postprocess_routes`, без изменений API/`render_pass()`.
- `TweakerPlugin/harness/lua/d3dtest.cxx` — тесты выбора всех маршрутов,
  исключения radial/player-reflection/bloom, очередей, порядка возврата,
  вложенного мира и `render_pass`.
- `TweakerPlugin/harness/projects/dev/dx_api10_object_routes_probe/` — исходник
  и манифест пробы; `TweakerPlugin/harness/scripts/dev/dx_api10_object_routes_probe.lua[.map]`
  — собранные бандл и карта.
- `Docs/scripting/api-reference.md` — список маршрутов `on_postprocess`,
  поведение `render_pass()` и ограничения `capture_mesh`.
- `Docs/scripting/authoring.md` — краткое руководство автора по новым
  маршрутам и overlay-only ограничениям.
- `Docs/Internal/Plans/Features/LuaD3D/lua-d3d-postprocess-routes.md` — этот
  документ: матрица покрытия, записи маршрутов, доказательства, сценарий.
- `Docs/Internal/Plans/Features/LuaD3D/lua-dx-re-report.md` — новые
  подтверждения CGR/IDA в §11.12 и полный разбор всех моделей в §11.13.
- `Docs/Internal/Plans/Features/LuaD3D/lua-directx-api-10-polish.md` — статус
  и ссылка на эту работу.
