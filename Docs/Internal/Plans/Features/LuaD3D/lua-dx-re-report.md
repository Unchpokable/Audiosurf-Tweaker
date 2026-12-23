# RE-отчёт: отображение 3D-объектов в игровой сцене Audiosurf (Quest3D 3.6)

Отчёт по §7 плана [Lua API для Direct3D 9 и графических каналов Quest3D](lua-directx-api.md).
Закрывает §7.1–7.5 в объёме, который достижим статическим реверсом, и отдельно перечисляет то,
что требует замера в живой игре.

**Уточнение после независимой перепроверки.** Поправки к порядку
постэффектов, точкам перехвата и слоту 67 приведены в [§10](#10-перепроверка-границы-hud-и-объектной-отрисовки).
Для этих выводов §10 уточняет исходные таблицы и список открытых вопросов.

**Статус на 7 декабря 2026 г.** Исследование выполнено полностью на исследовательской копии
`Audiosurf_Steam/` (в игре не запускалось, ничего в `engine/` не менялось). Все RVA ниже — от
image base `0x10000000`; все индексы каналов — из кэша графа `Tools/CgrPy/.cache/proj.pkl`
(157 групп, 131 255 каналов).

---

## 0. Итог: что это значит для API

Пять выводов, каждый — следствие разобранного кода, а не догадка.

1. **Устройство одно, и у него один владелец.** Во всей игре `d3d9.dll` импортирует ровно один
   модуль — канал `DirectGraphicsChannel`. Он держит `IDirect3D9*` и `IDirect3DDevice9*` в
   фиксированных полях и публикует их через экспортированные методы. Все остальные каналы
   получают его виртуальным интерфейсом (63 слота), а не импортом, поэтому `GetProcAddress`
   на `GetDirect3dDevice` ничего не находит: имя никто не импортирует.
   Для плагина это значит: **указатель на устройство берётся либо из своего `bind_device`
   (уже реализовано), либо из этого канала**; третьего пути в игре нет.

2. **Игра кэширует render states поверх COM.** `DirectGraphicsChannel::SetRenderState` —
   не проброс, а «сравни с тенью, при различии запиши и позови COM». Вне диапазона
   `7..0xAD` вызов молча игнорируется. Тот же кэш у sampler states (стадии 0–3) и
   texture-stage states (стадии 0–8). **Любая правка стейта из скрипта обязана вернуть
   прежнее значение до выхода из области**, иначе игра пропустит собственный `Set` («у меня уже
   так стоит»), и кадр поедет. Это не рекомендация, а условие корректности `StateStack`.

3. **Граница «3D нарисовано, HUD ещё нет» — не D3D-событие, а канальное.** В кадре ровно один
   `BeginScene` (канал `Command` с опкодом 0, `XX_StartHere #57`) и ровно один `EndScene`
   устройства — внутри `PresentChannel::CallChannel`. Между ними весь кадр, включая HUD.
   `EndScene`, который граф вызывает явно (`Command` опкод 1, `XX_StartHere #65`), —
   **пустышка** (проверено по таблице переходов: ветка 1 ведёт на эпилог функции).
   Значит «после сцены, до HUD» — это точка вызова `XX_gui::Do_GUI` внутри `Do_Gameplay`,
   а не граница D3D-сцены.

4. **Объектная отрисовка устроена как три уровня с чистыми виртуальными входами.**
   `3D Object` (слоты 17/18) → `Surface` (слоты 19/21; 20 = тело) → `ObjectData`
   (слот 22) → `DrawPrimitive/DrawIndexedPrimitive`. Каждый уровень — отдельный объект канала
   со своей vtable, то есть существующий `channel_shim` применим на любом из них. Для
   «дороги» и «машины» это подтверждено конкретными индексами и GUID типов.
   Проверка детей идёт по **базовому** GUID типа, поэтому производные типы попадают в те же
   вызовы: `ShaderSurface` (наследник `Aco_DX8_SurfaceChannel`) рисуется слотами 19/21,
   а `HLSLObject`/`Tune_*`/`Primitive` (наследники `Aco_DX8_ObjectDataChannel`) — слотом 22
   или своим `CallChannel`.

5. **Программируемый конвейер в игре есть, но не в игровых объектах.** Основная сцена —
   fixed-function: `SetFVF` + texture-stage states + `SetMaterial`. Шейдерные каналы
   (`ShaderSurface`, `HLSLObject`) используются пост-эффектами (Radial Blur, Edge Detection,
   Outline, Painting) и одним объектом сцены — океаном `HugeGround11` — и сами переставляют
   VS/PS. Отсюда: подменить **пиксельный** шейдер вокруг штатного draw объекта можно, но
   `ps_3_0` требует `vs_3_0`, а вершинные данные приходят через FVF — то есть подмена
   программы означает подмену обоих шейдеров и воспроизведение трансформации в VS.

---

## 1. Что именно исследовано

### 1.1 Сборка игры

| Модуль | Размер | MD5 | Роль |
|---|---:|---|---|
| `engine/QuestViewer.exe` | 69 632 | `aa68ead9d8186a70a27d9e8e2ffc7436` | shell: окно, message pump, `EngineLoop` |
| `engine/HighPoly.dll` | 131 072 | `1b03e01ceaec1a9d9f81e9b3808194a4` | ядро: `A3d_Channel`, группы, загрузчик; **D3D не импортирует** |
| `channels/E2D1C95B-…7AEE.dll` | 26 112 | `22dbf5bebe4be6962533c6348edc26e2` | `DirectGraphicsChannel` — единственный владелец D3D9 |
| `channels/5A4A4C8D-…8E3C.dll` | 11 264 | `17e7ff5bf3bdbbde58b10231365d9120` | `Present` — `EndScene` + `Present` |
| `channels/A550BB21-…6538.dll` | 36 864 | `4bb4c5c9f426611d342487915cd399b1` | `Command` — вся D3D-обвязка графа |
| `channels/10C20C0A-…BEC2.dll` | 16 384 | `a9281af2e2e1c5c7068634e9f617f6b4` | `3D Object` |
| `channels/3237CF29-…60F1.dll` | 26 112 | `4996188c8b07c60eb6134ed31b9f6ae8` | `Surface` |
| `channels/21A8923D-…8678.dll` | 35 328 | `c463bf4b0b100b637347884528d61a3a` | `3D ObjectData` (геометрия) |
| `channels/376A9C13-…C519.dll` | 12 800 | `1669fb5fc1995d5dd9685519d9a29379` | `Material` |
| `channels/BC052C38-…584A.dll` | 23 552 | `0d386421d7bffb1fcdda5173d9dfe730` | `Texture` |
| `channels/89E051CA-…B026.dll` | 20 480 | `cd8d6b264199d4ff892e6abf07bff7dc` | `RenderTexture` |
| `channels/AB37DFCA-…037A.dll` | 9 728 | `00f323d8b6b66ed611481567425db1c5` | `ClearScreen` |

Остальные размеры/хэши — по `channels.lst` (226 типов) и `engine/channels/` (242 модуля).
Конфигурация исследованной копии: `config.ini` — `resolutionwidth: autodetect`,
`runfullscreen: false`, то есть **оконный режим**, разрешение от рабочего стола.
Драйвер/обёртка D3D не измерялись (см. §9).

### 1.2 Инструменты и где лежат результаты

| Чем | Что делали | Где результат |
|---|---|---|
| CgrPy (`Tools/CgrPy`) | граф каналов: порядок кадра, индексы, параметры, RT | `Temp/RE/notes-frame.md`, `notes-rt.md`, `notes-objects.md` |
| IDA Pro 9.3 через `idalib` MCP | декомпиляция каналов, vtable, поля, кэши | базы `*.i64` рядом с DLL (созданы/сохранены) |
| PE-скан (CgrPy) | кто импортирует `d3d9`, кто вызывает слоты устройства | `Temp/RE/scan_d3d.py`, `scan_scene2.py` |

**Важно про методику.** Байтовый скан «кто вызывает `BeginScene`» по смещению `+0xA4`
даёт много ложных срабатываний: у интерфейса `DirectGraphicsChannel` свои слоты на тех же
смещениях (`+0xA4` = `GetViewPort`, `+0xA8` = `SetViewPort`), поэтому «EndScene» в скане
часто оказывается `SetViewPort`. Все выводы §3 сделаны по декомпиляции и таблицам переходов,
а не по скану; скан использован только чтобы выбрать модули-кандидаты.

---

## 2. Графическая подсистема движка

### 2.1 `Aco_DX8_DirectGraphicsChannel` — владелец устройства

Модуль `channels/E2D1C95B-1B84-4D94-A373-BEBABADF7AEE.dll`, 99 функций, 63 слота vtable
(`??_7Aco_DX8_DirectGraphicsChannel@@6B@` @ RVA `0x51F0`). Это **системный канал**: в графе
его нет ни в одной группе (`query find --type DirectGraphicsChannel` → 0 совпадений), движок
создаёт его сам по требованию первого графического канала (см. §2.6).

Поля (все подтверждены декомпиляцией `CreateD3D` / `ResetDevice` / `GetDirect3dDevice`):

| Смещение | Тип | Что |
|---|---|---|
| `+0x08` | `EngineInterface*` | унаследовано от `A3d_Channel` |
| `+0x7C` | `IDirect3D9*` | создан `Direct3DCreate9(0x20)` (D3D_SDK_VERSION = 32) |
| `+0x80` | `IDirect3DDevice9*` | **то, что нужно**; `nullptr` до создания и после потери |
| `+0x90` | int | windowed (1) / fullscreen (0) |
| `+0x94`, `+0x98` | int | back buffer width / height |
| `+0xA4` | `D3DPRESENT_PARAMETERS` | 0x38 байт, заполняется и `memset`-ится целиком |
| `+0xAA8` | int | `multiSampleCount` — **желаемое** число сэмплов |
| `+0xE0` | `HWND` | hDeviceWindow |
| `+0xF4`, `+0xF8` | int | refresh rate (fullscreen) / desktop format (windowed) |
| `+0xFC` | `D3DDEVTYPE` | тип устройства |
| `+0x2BC` | bool | «есть stencil»: принят `D3DFMT_D24S8` |
| `+0x2C0 + 4*state` | `DWORD[7..0xAD]` | теневой кэш render states |
| `+0x608 + 4*(type+30*stage)` | — | кэш texture-stage states (стадии 0–8, type 0–24) |
| `+0x9C8 + 4*(type+14*stage)` | — | кэш sampler states (стадии 0–3, type 0–11) |

`GetDirect3dDevice` (RVA `0x1FD0`, экспорт `?GetDirect3dDevice@Aco_DX8_DirectGraphicsChannel@@UAEPAUIDirect3DDevice9@@XZ`):

```c
IDirect3DDevice9* GetDirect3dDevice() {
    if (!this->device_) vtable[51](this);   // CheckDeviceRestore
    return this->device_;
}
```

То есть **аксессор сам пытается восстановить потерянное устройство** (не чаще раза в секунду,
см. §2.5). `Release` не нужен: указатель заимствованный, владеет им канал.

### 2.2 Публичный интерфейс графики (vtable, 63 слота)

Имена сняты сопоставлением адресов с таблицей экспортов (`cgrpy vtdump`, `--type` не нужен,
vtable экспортируется). Пригодные к использованию слоты:

| Слот | `+` | Метод |
|---:|---:|---|
| 18 | `0x48` | `CreateD3D` → `bool` |
| 19 | `0x4C` | `GetDirect3d` → `IDirect3D9*` |
| **20** | **`0x50`** | **`GetDirect3dDevice` → `IDirect3DDevice9*`** |
| 21/22 | `0x54`/`0x58` | `SetProjectionMatrix` (матрица / 4 float) |
| 24 | `0x60` | `SetBackBufferSize(int,int,bool)` |
| 25/26 | `0x64`/`0x68` | `GetBackBufferWidth` / `GetBackBufferHeight` |
| 27/28 | `0x6C`/`0x70` | `SetWindowMode` / `GetWindowMode` |
| 29 | `0x74` | `GetUseStencilBuffer` |
| 30 | `0x78` | `SetWindowHandle` |
| **31** | **`0x7C`** | **`ResetDevice` → `bool`** |
| 32 | `0x80` | `InvalidateDeviceObjects` (обходит детей, слот 17) |
| 33 | `0x84` | `SetDeviceStates` → `bool` (ре-синк кэшей) |
| **34** | **`0x88`** | **`SetRenderState(state, value)`** — с кэшем |
| **35** | **`0x8C`** | **`SetMultiSampleCount(int)`** — одно поле |
| 41/42 | `0xA4`/`0xA8` | `GetViewPort` / `SetViewPort` (`D3DVIEWPORT9` по значению) |
| 46/47 | `0xB8`/`0xBC` | `SetDestinationCoords` / `GetDestinationCoords` |
| 50 | `0xC8` | `GetDeviceCaps` → `D3DCAPS9` по значению |
| 51 | `0xCC` | `CheckDeviceRestore` |
| 53 | `0xD4` | `CheckAABBVisible(min, max)` — отсечение по мировым AABB |
| **57** | **`0xE4`** | **`SetTextureStageState(stage, type, value)`** — с кэшем |
| **58** | **`0xE8`** | **`SetSamplerState(stage, type, value)`** — с кэшем |
| 60 | `0xF0` | `DrawLine(a, b)` |

**Чего в интерфейсе нет:** `BeginScene`, `EndScene`, `Clear`, `Present`, `CreateTexture`,
`CreateVertexBuffer`, `SetTransform`, `SetStreamSource`, `SetIndices`, `DrawPrimitive`. Всё это
делается прямыми вызовами COM через `GetDirect3dDevice()` — и именно поэтому единственный
`EndScene` в кадре находится в `Present`, а не в интерфейсе.

### 2.3 Создание устройства

`CreateD3D` (RVA `0x33F0`), сокращённо:

```c
hwnd = engine->vt[4]();                          // EngineInterface::GetWindowHandle(), 0 аргументов
this->hwnd_ /*+0xE0*/ = hwnd;
if (!DirectX9Installed()) { ShowDebugMessage("Please install DirectX 9.0C..."); return false; }
d3d_ = Direct3DCreate9(32);
d3d_->GetAdapterDisplayMode(0, &mode);
// глубина: D24S8, если поддержана как depth-stencil И совпадает с форматом адаптера
depthFmt = 80;                                   // D3DFMT_D16
if (SUCCEEDED(d3d_->CheckDeviceFormat(0, devType, mode.Format, D3DUSAGE_DEPTHSTENCIL,
                                      D3DRTYPE_SURFACE, D3DFMT_D24S8))
 && d3d_->CheckDepthStencilMatch(0, devType, mode.Format, mode.Format, D3DFMT_D24S8) >= 0)
     { depthFmt = 75 /*D24S8*/; this->hasStencil_ = 1; }
memset(&presentParams_, 0, 0x38);
presentParams_.BackBufferWidth  = width_;
presentParams_.BackBufferHeight = height_;
presentParams_.BackBufferFormat = mode.Format;
presentParams_.SwapEffect       = D3DSWAPEFFECT_DISCARD;   // 1
presentParams_.hDeviceWindow    = hwnd;                    // тот же GetWindowHandle()
presentParams_.Windowed         = windowed_;
presentParams_.EnableAutoDepthStencil = TRUE;
presentParams_.AutoDepthStencilFormat = depthFmt;
presentParams_.PresentationInterval   = windowed_ ? D3DPRESENT_INTERVAL_IMMEDIATE : 0;
d3d_->GetDeviceCaps(0, devType, &caps);                    // vt[14]
flags = (caps.DevCaps & D3DDEVCAPS_HWTRANSFORMANDLIGHT) ? D3DCREATE_MIXED_VERTEXPROCESSING    // 0x80
                                                       : D3DCREATE_SOFTWARE_VERTEXPROCESSING; // 0x20
if (presentParams_.BackBufferFormat == D3DFMT_X8R8G8B8) presentParams_.BackBufferFormat = D3DFMT_A8R8G8B8;
hr = d3d_->CreateDevice(0 /*Adapter*/, devType, hwnd, flags,
                        &presentParams_, &device_);   // vt[16], call site 0x1000364F
// hr разбирается по коду: 0x8876086C = D3DERR_INVALIDCALL, 0x8876086E = NOTAVAILABLE,
// 0x8876017C = OUTOFVIDEOMEMORY → ShowDebugMessage + "Tried to create a 3d device and failed"
```

Создание устройства делает **сам канал**: `IDirect3D9::CreateDevice` вызывается прямо здесь
(слот 16, `call [eax+0x40]` на `0x1000364F`), а не через движок. Указатель на устройство
`CreateDevice` пишет в `this+0x80`.

Практические следствия:

- **`D3DCREATE_PUREDEVICE` не используется.** Значит `GetRenderState`, `GetSamplerState`,
  `GetTextureStageState`, `GetTransform`, `GetViewport` на этом устройстве работают штатно —
  это то, на чём стоит `state_scope` плагина.
- Вершинная обработка — `MIXED` (на железе с HW T&L) или `SOFTWARE`. `D3DCREATE_HARDWARE_…`
  не используется никогда.
- **Back-buffer формат всегда `A8R8G8B8`** (X8 конвертируется), даже если рабочий стол X8.
- `PresentationInterval = IMMEDIATE` в оконном режиме, то есть **vsync выключен**; во
  полноэкранном режиме остаётся 0 (`D3DPRESENT_INTERVAL_DEFAULT`).
- `SwapEffect = DISCARD`, `BackBufferCount = 0` (в `D3DPRESENT_PARAMETERS` после `memset`
  не выставляется) — рантайм трактует это как один back buffer.

Отпечаток реверса этого места уже был в `Docs/Internal/skybox-procedural.md` («игра создаёт
устройство в MIXED или SOFTWARE, без PUREDEVICE»); здесь он подтверждён построчно и дополнен
глубиной, форматами и интервалом презентации.

### 2.4 `ResetDevice` — единственный путь смены режима

`ResetDevice` (RVA `0x12D0`) — не «просто Reset»: он **пересобирает** `D3DPRESENT_PARAMETERS`
и, если `Reset` не удался, **пересоздаёт устройство целиком**.

```c
if (!device_ || !d3d_) CreateD3D();
if (!device_) return false;
d3d_->GetAdapterDisplayMode(0, &mode);
depthFmt = D3DFMT_D16;
if (windowed_) {
    if (формат D24S8 поддержан и совпадает) { hasStencil_ = 1; depthFmt = D24S8; }
    if (multiSampleCount_ > 0)
        for (i = 0; i < 16; i++)
            if (SUCCEEDED(d3d_->CheckDeviceMultiSampleType(0, devType, mode.Format, TRUE, i, NULL))
             && i < multiSampleCount_)
                msaaType = i;                    // наибольший поддержанный, не больше желаемого
} else { то же с adapterFormat_ }
memset(&presentParams_, 0, 0x38);
... BackBufferWidth/Height, BackBufferFormat (X8→A8), SwapEffect=1, hDeviceWindow,
    Windowed, EnableAutoDepthStencil=1, AutoDepthStencilFormat=depthFmt ...
if (msaaType != -1) presentParams_.MultiSampleType = msaaType;   // иначе остаётся 0 (NONE)
if (windowed_) presentParams_.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
vtable[32](this);                            // InvalidateDeviceObjects
if (FAILED(device_->Reset(&presentParams_))) {
    device_->Release(); device_ = nullptr;
    d3d_->Release();    d3d_    = nullptr;
    CreateD3D();                             // полное пересоздание
    if (!device_ || FAILED(device_->Reset(&presentParams_))) {
        ShowDebugMessage("Failed to reset device");
        device_ = nullptr; d3d_ = nullptr; return false;
    }
}
SetDeviceStates();                           // ре-синк кэшей
```

Ключевые факты для §7.4 и §7.2:

- **`MultiSampleType` в present params вычисляется, но `MultiSampleQuality` не выставляется
  никогда** — всегда 0.
- MSAA включается **только через `SetMultiSampleCount(n)` + `ResetDevice()`**, то есть ценой
  полного Reset устройства (ресурсы `D3DPOOL_DEFAULT` при этом теряются).
- `SetFullScreenDeviceMode` (RVA `0x25F0`) зовёт `CreateDevice` **заново**, а не `Reset`;
  это отдельный путь смены режима (и известная причина падений на `CreateCubeTexture` после
  перехода в fullscreen — см. `skybox-procedural.md`).
- Ветка ошибки разобрана по коду; воспроизводится ли failed `Reset` штатно — не проверялось.

### 2.5 Кэши состояний — главное для `StateStack`

```c
void SetRenderState(DWORD state, DWORD value) {          // RVA 0x1610, экспорт по имени
    if (device_ && state >= 7 && state <= 0xAD && value != shadow_[state]) {
        shadow_[state] = value;
        device_->SetRenderState(state, value);           // vt[57]
    }
}
void SetSamplerState(DWORD stage, D3DSAMPLERSTATETYPE type, DWORD value) {   // 0x16C0
    if (device_ && stage <= 3 && type <= 11 && value != cache_[stage][type]) {
        cache_[stage][type] = value;
        device_->SetSamplerState(stage, type, value);    // vt[69]
    }
}
void SetTextureStageState(DWORD stage, D3DTEXTURESTAGESTATETYPE type, DWORD value) {  // 0x1660
    if (device_ && stage <= 8 && type <= 24 && value != cache_[stage][type]) {
        cache_[stage][type] = value;
        device_->SetTextureStageState(stage, type, value);  // vt[67]
    }
}
```

Три следствия, каждое меняет дизайн `StateStack`:

1. **`state` вне `7..0xAD` (7..173) не доходит до устройства вообще.** В частности
   `D3DRS_SCISSORTESTENABLE = 174`, `D3DRS_SEPARATEALPHABLENDENABLE = 206`,
   `D3DRS_COLORWRITEENABLE1..3 = 190..192` через этот путь поставить нельзя (только напрямую
   на устройстве). `D3DRS_MULTISAMPLEANTIALIAS = 161` — в диапазоне.
2. **Стадии сэмплеров ограничены тремя, texture-stage — восемью.** Игра рисует максимум
   четырьмя стадиями (Surface ставит до 7, но `SetSamplerState` примет только 0–2).
3. **Кэш восстанавливается из устройства после Reset.** `SetDeviceStates` (RVA `0x1720`,
   2164 байта) — это не «выставить дефолты», а **ре-синк**: он читает `GetRenderState` по
   списку из 103 состояний (`word_10008020`), `GetTextureStageState` (стадии 1–8, типы
   22/23/24/26/27/28/32), `GetSamplerState` (стадии 0–2, типы 1–13) и складывает прочитанное
   обратно в теневые массивы, потом заново ставит проекцию, курсор, `SetGammaRamp`.

   Практический вывод: **после Reset кэш игры равен фактическому состоянию устройства**, и
   скриптовые правки, сделанные до Reset, не «залипают» во мнении игры — их просто нет.

`InvalidateDeviceObjects` (RVA `0x2B40`) обходит детей канала и зовёт их слот 17
(`InvalidateDeviceObjects`) — общий путь инвалидации ресурсов при потере устройства.

`CheckDeviceRestore` (RVA `0x2000`):

```c
if (!device_ && window == GetActiveWindow() && GetTickCount() - lastTry_ > 1000) {
    ResetDevice();
    lastTry_ = GetTickCount();
}
```

То есть восстановление **ленивое, по обращению**: его триггерит первый, кто позвал
`GetDirect3dDevice()` (или `Present`, см. §3.6). Никакого отдельного «restore-потока» нет.

### 2.6 Как получить `IDirect3DDevice9` снаружи

Три пути, в порядке убывания пригодности для плагина.

**A. Свой `bind_device` (уже реализовано).** `framework/d3d9_hooks.cxx` детурит
`Direct3DCreate9`, затем `IDirect3D9::CreateDevice`, и на первом успешном устройстве ставит
хуки по vtable. Это единственный путь, который видит **все** устройства, включая временные
и пересозданные, и который уже учитывает `Reset`. Для §7.2 рекомендация: **источник истины —
`g_bound_device`**, а канал `DirectGraphicsChannel` использовать как перекрёстную проверку.

**B. Через `EngineInterface::GetUniqueChannel`.** Слот 17 (`0x44`) —
`GetUniqueChannel(GUID, const char* Source)`. Он сканирует список `engine->uniqueChannels_`
(`engine+0x04`) и возвращает **существующий** канал с этим GUID типа; создаёт только если
такого нет.

```c
static const GUID kDirectGraphics = { 0xE2D1C95B, 0x1B84, 0x4D94,
                                      { 0xA3,0x73,0xBE,0xBA,0xBA,0xDF,0x7A,0xEE } };
using GetUniqueChannelFn = A3d_Channel* (__thiscall*)(EngineInterface*, GUID, const char*);
A3d_Channel* dg = ((GetUniqueChannelFn)engine->vt[17])(engine, kDirectGraphics, nullptr);
IDirect3DDevice9* dev = dg ? *(IDirect3DDevice9**)((char*)dg + 0x80) : nullptr;
```

Оговорки: до инициализации движка метод печатает отладочное сообщение и возвращает `nullptr`;
если канала ещё нет — он его создаст (для `DirectGraphicsChannel` это безвредно: движок
создаёт его и сам, при первом графическом канале).

**C. Пройти `uniqueChannels_` самому** (без вызова, который может создать):
`EngineInterface+0x04` — объект-список; слот 16 (`+0x40`) — количество, слот 18 (`+0x48`) —
элемент по индексу. Сравнение — по `channel->GetChannelType()` (слот 4, `ChannelType` 0x84
байта, GUID типа по `+0x50`, базовый GUID по `+0x60`).

Как каналы получают тот же интерфейс: `DoDependencyInit(A3d_List*)` → `A3d_Channel::AddChannelGuidDepend(GUID, list)`
(`HighPoly` RVA `0xAFC0`): если в списке уже есть канал с этим GUID — берёт его, иначе создаёт
`EngineInterface::InitChannelFromType(GUID, group, flag)`. Указатель кладётся в поле канала:
`+0x7C` у `Present`, `Surface`, `3D ObjectData`, `ClearScreen`; `+0x84` у `Command`.

### 2.7 Поток, время жизни, отказные состояния

- Граф, `WndProc` и все вызовы D3D идут **на одном потоке** — том, который крутит `EngineLoop`
  в `QuestViewer.exe` (`reversing-journal-engine.md` §4.1). Синхронизация нужна только против
  IPC-потока плагина.
- `device_` появляется на `CreateD3D` и обнуляется на неудачном `Reset`, на `SetFullScreenDeviceMode`
  и в деструкторе. Между этими событиями указатель стабилен.
- `nullptr` — штатное состояние: `GetDirect3dDevice` вернёт его, если восстановление не удалось;
  все потребители в игре проверяют результат (например `3D Object`, `Surface`, `ObjectData`,
  `Present` — каждый начинает с проверки).
- **`D3DCREATE_PUREDEVICE` нет**, поэтому любые `Get*` на устройстве допустимы.
- Ресурсы `D3DPOOL_DEFAULT` (в том числе render target'ы `RenderTexture`) умирают на `Reset`;
  каналы пересоздают их через `InvalidateDeviceObjects`/`RestoreTexture`.

---

## 3. §7.1 Граница игровой сцены

### 3.1 Верх кадра

Стартовый канал группы меняется на ходу (`SetNewStartChannel`), поэтому «корень кадра» —
не фиксированный `#1`. Фактическая цепочка в игре:

```
EngineControl::EngineLoop()            (HighPoly RVA 0x10B10)
 └ EngineInterfaceExt::IncreaseTreeCount()
 └ A3d_ChannelGroup::CallStartChannel()  у стартовой группы
    └ XX_StartHere #5338 Do_StartFromExternal   ← стартовая группа игры
       └ #3765 Start → #3767 If → #900 StartChannel
          [0]  #905  OneTime                    (Detail)
          [1]  #68   Do_ClearScreen  → #52 [ClearScreen]   ← Clear ВНЕ сцены
          [2]  #69   Do_BeginScene   → #62 If → #57 [Command COVA=0 'Begin Scene']
          [3]  #1802 OneTime                    (CAPs, опции)
          [4]  #59   Do_WindowState
          [5]  #39   Do_StartupScreens → … → #24 Do_Gameplay
          [6]  #58   Do_WindowStateButtons      (2D-кнопки окна)
          [7]  #5    Do_MouseState              (курсор)
          [8]  #5341 Do_ShowBASS_Error
          [9]  #70   Do_EndAndPresent → #67 If → #63 → #65 [Command COVA=1 'End Scene']
                                                    → #64 [Present]
          [10] #356, [11] #4170, [12] #3650     (двойной клик, константа, пустой OneTime)
```

`#900` имеет **13** детей, а не 8 (при глубине обхода 2 хвост прячется) — это важная
поправка к «8 шагов», которые перечислялись в предыдущих заметках.

Внутри `Do_Gameplay #24` порядок отрисовки:

```
Do_RenderGameWorld #45   → RenderCommon::Do_GenerateDynamicTextures
                         → Render_IndustrialTunnel::Do   (весь 3D-мир + пост-обработка мира)
                         → RenderCommon::Do              (общие пост-эффекты/фон)
Do_GUI #2                → XX_gui::Do_GUI, XX_PauseScreen::Do, AlertWindow::Do   ← HUD игры
…игровая логика…
Do_ScreenEffect #6162    → Color Correction / Negative через Command 'Copy backbuffer'
```

### 3.2 `BeginScene` / `EndScene` / `Clear` — что установлено точно

Канал `Command` (`Aco_DX8_Command`, `A550BB21`) — это **вся D3D-обвязка, доступная из графа**.
`CallChannel` (RVA `0x1DE0`) — диспетчер по полю `this+0x80` (его пишет `SetCommand`), таблица
переходов лежит по RVA `0x10002ED0`. Проверенные ветки:

| опкод | что делает |
|---:|---|
| **0** | `dev = dg->GetDirect3dDevice(); dev->BeginScene();` (vt[41]) |
| **1** | **`break` → эпилог. Ничего.** |
| 2/3/4 | `SetRenderState(8 FILLMODE, 1/2/3)` — POINT/WIREFRAME/SOLID |
| 5/6 | `SetRenderState(9 SHADEMODE, 1/2)` |
| 7 | `PostMessage(WM_CLOSE)` |
| 8/9 | `SetRenderState(14 ZWRITEENABLE, 1/0)` |
| 10/11 | `SetRenderState(7 ZENABLE, 1/0)` |
| 12 | `dev->Clear(0, 0, D3DCLEAR_ZBUFFER /*2*/, 0, 1.0f, 0)` — **только z**; это и есть `'Z - Buffer Clear'` из графа |
| **13/14** | **`SetRenderState(161 MULTISAMPLEANTIALIAS, 1/0)`** |
| 15/16/17 | `SetRenderState(22 CULLMODE, 1/2/3)` |
| 18 | для i<8: `dev->SetTexture(i, NULL)`, `SetRenderState(128+i WRAP, 0)`, `SetTextureStageState(i, 11, 0)`, … |
| 19 | stencil: `52 STENCILENABLE=1`, `57 STENCILREF=1`, `56 STENCILFUNC=4`, `55 STENCILPASS=1` |
| 20 | `SetRenderState(52 STENCILENABLE, 0)` |
| 21 | viewport из четырёх Value-детей + `SetViewPort` |
| 22/23 | `SetSamplerState(0, 5/6/7, 1 или 2)` — фильтрация вкл/выкл |
| 24 | `dev->EvictManagedResources()` (vt[5]) |
| **29** | **`dg->SetMultiSampleCount(value)` + `dg->ResetDevice()`** |
| 31 | обнуление мировых матриц и texture-stage resultarg |
| 33/34 | копия back buffer → текстура (`GetRenderTarget`/`GetSurfaceLevel`/`StretchRect`) |
| 35/36/37 | user clip planes |
| 38–40 | океан (`CreateLargeImage`, bump/displace) |

Отсюда — три твёрдых факта для §7.1:

1. **`BeginScene` в кадре ровно один**, и его даёт `Command` с опкодом 0 (`XX_StartHere #57`,
   исполняется как шаг 2 `StartChannel`). Остальные 7 инстансов `Begin Scene`/`Begin 3D Scene`/
   `BeginScene` в проекте — сироты без родителей и импортёров: `XX_StartHere #5343`,
   `RenderCommon #5614`, `StatCollector #373`, `unprotected #373`, `Highway #488`, загрузчик
   `#64`, `Preloader #40`.
2. **`EndScene` устройства в кадре ровно один** — внутри
   `Aco_DX8_PresentChannel::CallChannel` (RVA `0x1420`, вызов на `0x18BE`), сразу перед
   `Present` (RVA `0x19AE`). Явный `End Scene` из графа (`Command` опкод 1) — **пустышка**;
   проверено таблицей переходов: элемент 1 указывает на `0x10002EB5`, а это эпилог
   (`mov ecx,[esp+0x1E8]; pop edi; pop esi; pop ebp; mov fs:[0],ecx; pop ebx; add esp,0x1E4; ret`).
3. **`Clear` бывает и до `BeginScene`, и внутри сцены.** `ClearScreen` (тип `ClearScreen`,
   `Aco_DX8_ClearScreen`, RVA `0x1120`) вызывает только `dev->Clear(0, NULL, flags, color, 1.0f, 0)`;
   пара «поле → бит флага» снята с аксессоров: `+0x80` = `SetClearZBuffer` → `D3DCLEAR_ZBUFFER` (2),
   `+0x81` = `SetClearColorBuffer` → `D3DCLEAR_TARGET` (1), `+0x82` = `SetClearStencilBuffer` → 4,
   причём stencil-бит добавляется только если `dg->GetUseStencilBuffer()`; цвет — `D3DCOLOR`,
   собранный из Value-детей 0/1/2 (каждый × 255). Ни `BeginScene`, ни `EndScene` он не делает.
   Первый `Clear` (`XX_StartHere #52`) идёт **до** `BeginScene` — для D3D9 это законно.
   Все 30 инстансов имеют `CLCO=1 CLZB=1 CSSB=1`, то есть чистят всё.

**Открытый вопрос (и он важный).** В `Docs/Internal/skybox-geometry.md` и `skybox-replacer-roadmap.md`
зафиксировано измерение: «`EndScene` случается больше одного раза за показанный кадр». Статический
разбор говорит, что в кадре один `EndScene` (в `Present`). Объяснения, которые надо различить
замером: (а) в те сессии было несколько *графовых* кадров на один `Present` (движок гоняет
`EngineLoop` свободно, до 625 Гц в замере boot-журнала); (б) `EndScene` зовёт ещё какой-то модуль,
не попавший в разбор (кандидаты — `HLSLObject`, `ShaderSurface`, `CustomTexture`); (в) замер
попадал на переходные режимы (загрузка/меню/сворачивание). Пока это не различено, контракт
`tw.dx.on_frame` должен опираться **на канал `Present`**, как и оверлей сейчас, а не на счётчик
`EndScene`.

### 3.3 `RenderNormal` — 49 шагов

`#1320 RenderNormal` → `#2602 Do_SetConstants` (2× `Set Value`) + `#905` (49 детей) + `#6189`
(пост-обработка). Порядок = порядок детей `ChannelCaller`.

| # | канал | что делает |
|---:|---|---|
| 0 | `#6177 Do_RedrawExtrusions` | пересборка `Tune_Wall`-буферов **до** любой отрисовки |
| 1 | `#516 Set Value` | — |
| 2 | **`#0 DX8 ClearScreen`** | цвет + Z + stencil; цвет = `StartGroup::WhiteBackground?` |
| 3 | `#1425 Do_GameplayCam` | камера |
| 4 | `#3907 Do_RadialBlurRender` | условный пре-пасс: своя камера, `Do_RenderPlayerDupe`, копия кадра в `RenderTexture_Radial #3793` (512×512), `ClearScreen2 #3897` |
| 5 | `#1600 Do_RenderBloomPass` | пре-пасс: `ClearScreen #4493`, «чёрный» проход сцены, копия кадра в `#1633` (512×512), z-clear `#1634`, `ClearScreen #1718` |
| 6 | `#769 Do_PsychadelicBackgroundWind` | ветвление по режиму → `CopyPasteBuffer::Do_RenderStuff` |
| 7 | `#2707 Do_RenderSkySphere` | небо (`CopyPasteBuffer::Do_RenderSkySphere`) |
| 8 | `#1425` | камера |
| 9 | `#2821 Do_RenderWireGlobe` | |
| 10 | `#1932 Do_RenderDebris` | `Do_TitleScreenCam`, `Z Clear #5229`, `Tune_Forest` ×3 |
| 11 | `#1425` | камера |
| 12 | `#4400 Do_RenderRoadSupports` | **пустой `ChannelCaller`** (0 детей) |
| 13 | `#6128 Do_RenderColorRunners` | |
| 14 | `#6955 Do_RenderBackgroundSetPieces` | |
| 15 | `#6641 Do_RenderStations` | `ChannelSwitch #5904` + `Command 'Z - Buffer Clear' #6642` |
| 16 | `#361 Do_renderBoss` | |
| 17 | `#362 Do_renderMinions` | |
| 18 | `#4266 Do_RenderFinishLine` | |
| 19 | `#6787 Do_RenderSetPieces` | |
| 20 | `#1027 Do_LaneLines` | разметка: 5 `Tune_Wall` в 5 объектах |
| 21 | `#4491 Do_RenderTrafficPowerups` | |
| 22 | `#1425` | камера |
| 23 | `#967 Do_ShoulderLines` | обочины: `SolidPipe_Rail`/`SolidPipe`, по 2 `Surface` |
| 24 | `#368 ChannelCaller` | **пустой** |
| 25 | `#2165 Do_RenderChainspans` | |
| 26 | `#1425` | камера |
| 27 | `#6434 RenderTraffic` | трафик |
| 28 | `#6949 Do_RenderPlayerCarReflection` | отражение машины **без RenderTexture** |
| 29 | `#1425` | камера |
| 30 | `#108 Do_RenderRoadclif` | стены тоннеля (`Tune_Wall` + `CliffWall*`) |
| **31** | **`#523 Do_RenderRoad`** | **дорога: 1 объект `#7477`, 1 Surface `#7485`** |
| 32 | `#5677 Do_RenderTrafficBoxBlurShadows` | |
| 33 | `#6970 Do_RenderNinjasLittleHelper` | |
| **34** | **`#519 Do_RenderPlayer`** | **машина: импорт `RenderCommon::Do_RenderPlayer` → `PlayerCar::Do_Render`** |
| 35 | `#4759 Do_Thrusters` | выхлоп (`Tune_Thruster`) |
| 36 | `#6972 Do_RenderCopyPasteBuffer_DumptyPointman` | `CopyPasteBuffer::Do_Render` |
| 37 | `#1920 Do_RenderPuzzleBlocks` | решётка тайлов |
| 38 | `#2143 Do_RenderTileNumbers` | |
| 39 | `#2063 Do_RenderEraserEffect` | |
| 40 | `#2070 Do_RenderHitCarHusk` | `TrafficHusks::Do_Render` (**пустой**) |
| 41 | `#1282 Do_RenderPlayerShadow` | `RenderCommon::Do_RenderPlayerDropShadow` |
| 42 | `#6823 Do_RenderCloudParticles` | |
| 43 | `#4486 Do_RenderMorpheusArrows` | |
| 44 | `#1415 Do_RenderScoreMutiplier` | |
| 45 | `#776 Do_RenderNeonRings` | `Tune_Forest` + `Tex_ring*` |
| 46 | `#354 Do_renderMissiles` | **пустой** |
| 47 | `#85 Do_RenderLaserBlasts` | |
| 48 | **`#2142 Do_RenderBloom`** | `Command 'Z Clear'` + `#1655 Do_RenderColorBufferOutput`; цепочка RT 128→128→64→64→64→64 |

Ветка B `#6189`: `#3785 Do_FullSceneRadialBlur` → `#528 Do_ScreenSpaceGraphics`.

Три вещи, которые видно только в такой развёртке:

- **`Do_GameplayCam` вызывается семь раз** (шаги 3, 8, 11, 22, 26, 29) — камера
  переустанавливается между группами объектов, часть слоёв рисуется с другой проекцией.
- **Экструзии пересобираются шагом 0**, до любой отрисовки.
- **Прозрачное идёт последним** (тайлы 37, кольца 45, блум 48) — порядок в этом списке и есть
  порядок блендинга.

### 3.4 `RenderMinimalist` — 21 шаг

`#7357`: `Do_RedrawExtrusions`, `#516`, `#0 ClearScreen`, `Do_GameplayCam`, `Do_LaneLines`,
`Do_RenderTrafficPowerups`, `Do_GameplayCam`, `Do_RenderTraffic`, `Do_GameplayCam`,
`Do_RenderRoad`, `Do_ShoulderLines`, `Do_RenderPlayer`, `Do_Thrusters`,
`Do_RenderPuzzleBlocks`, `Do_RenderEraserEffect`, `Do_RenderNinjasLittleHelper`,
`Do_RenderMorpheusArrows`, `Do_RenderCopyPasteBuffer_DumptyPointman`, `Do_RenderNeonRings`,
`Do_RenderScoreMutiplier`, `Do_ScreenSpaceStuff` ( = `#528` + `If #7330` → `Do_FunWithMirrors`).

Нет неба, дебриса, клиффов, блума, radial blur, отражения машины, станций, финиша, set pieces,
номеров тайлов, husks, тени игрока, облаков, лазеров, ракет. **Ни одного render target'а** до
самого конца (и `Do_FunWithMirrors` — только в freeride).

### 3.5 Render target'ы: кто и когда

> Положение `#1811` и экранных эффектов в фактическом игровом графе
> уточнено в [§10.1](#101-мир-и-hud).

Инвентарь: 35 инстансов `RenderTexture` (18 в `Render_IndustrialTunnel`, 16 в `XX_StartHere`,
1 в `gui/XX_gui`), 2 `CubeTexture`, 1 `MediaTexture`, 3 `CustomTexture`, 1 `CustumTexture05`.
Типов `RenderBuffer`/`CopyPasteBuffer` в этой сборке **нет**; `SaveRenderBuffer` есть, но
инстансов 0.

Параметры RT в графе: `TEXW`/`TEXH` (размер; `0xFFFFFFFF` = «как back buffer»), и шесть
булевых чанков канала, чья семантика снята из `LoadChannel` и одноимённых аксессоров:

| чанк | поле | аксессор |
|---|---|---|
| `RTEF` | `+0x230` | `GetIfRenderEachFrame` |
| `RTBS` | `+0x231` | `GetUseBackBufferSize` |
| `RHDR` | `+0x232` | `GetUseHDRTarget` |
| `RHCS` | `+0x233` | `GetUseClearScreen` |
| `RHBB` | `+0x234` | `GetUseBackBufferRender` |
| `RHXB` | `+0x235` | `GetUseARGB` |

По всем 35: `RTEF=1`, `RTBS=1` у 10 (все с именами `*_ExactSize` или в меню), **`RHDR=0` и
`RHCS=0` у всех** — то есть HDR-таргетов нет и RT себя не очищают. **Формата (`D3DFORMAT`)
в графе нет вообще.**

`RenderTexture::CallChannel` (RVA `0x13B0`) = вызов слота 76, `RenderInTexture(bool)` (RVA `0x2510`):

```
если (!CheckRenderCount()) return;
сохранить viewport (dg->vt[41]) и трансформы 2,3 (dev->vt[45])
если текстуры нет — создать (с учётом RTBS: сравнить desc с desc back buffer'а, при различии пересоздать)
если текстура есть:
    сохранить текущие RT (dev->vt[38]) и depth (dev->vt[40]) в поля +0x1F8/+0x1FC
    если RHBB: StretchRect(back buffer → своя поверхность)        (dev->vt[34])
    иначе:     SetRenderTarget(0, своя поверхность) (vt[37]) + SetDepthStencilSurface(vt[39])
    если RHCS или принудительно: dev->Clear(0,0,7|3, цвет, 1.0, 0)
    если !принудительно: для каждого ребёнка — child->CallChannel()      ← вот где рисуются дети
    восстановить RT и depth из +0x1F8/+0x1FC, Release обоих
    восстановить viewport и трансформы 2,3
```

**Ключевой факт:** `RenderInTexture` **не закрывает и не открывает сцену** — он только
переставляет target на время детей. Значит вложенные `BeginScene/EndScene` в игре не нужны,
и «один `BeginScene` на кадр» совместим с переключением RT.

Как это выглядит в кадре по умолчанию:

- `Options::PostProcessorID` по умолчанию **0** (`Support/Options.cgr #537 = 0`), поэтому мир
  рисуется **прямо в back buffer**, а пост-эффекты работают по схеме «скопировать back buffer
  в текстуру → `Command 'Copy back buffer…'` → нарисовать полноэкранный квад с этой текстурой».
  `Command` опкоды 33/34 — это и есть копия (`GetRenderTarget` → `GetSurfaceLevel` → `StretchRect`).
- Единственное «настоящее» переключение RT — верхний уровень `XX_StartHere #1806`:
  при `HasPixelShaderSupport? && PostProcessorID > 0` весь мир (включая `Render_IndustrialTunnel::Do`)
  рисуется в `#1811 'DX8 RenderTexture'` 1024×1024, потом `Do_RenderTexturePanel`.
- `Do_ScreenEffect` (`XX_StartHere #7050`) при `PostProcessorID = 3` копирует кадр в
  `#7059 RenderTexture_1024` (Outline), при `4` — в `#1771 RenderTexture_512` (Painting),
  в freeride — в `#7082 RenderTexture_ExactSize` (зеркала).

### 3.6 Граница для `tw.dx.on_frame`

Измеренная последовательность одного представленного кадра:

| Этап | Кто | D3D-состояние |
|---|---|---|
| 0 | `EngineLoop` → `XX_StartHere #900` | сцена закрыта |
| 1 | `#68 Do_ClearScreen` → `#52 ClearScreen` | `Clear(цвет+z+stencil)` **вне сцены** |
| 2 | `#69 Do_BeginScene` → `Command COVA=0` | `BeginScene()` |
| 3 | `#45 Do_RenderGameWorld` → `Render_IndustrialTunnel::Do` | сцена открыта, target = back buffer; внутри — пре-пассы с копией кадра и (`PostProcessorID>0`) один RT-проход |
| 4 | `Render_IndustrialTunnel` шаги 4,5,48 + `#3785`, `#528` | пост-обработка мира в back buffer |
| 5 | **`#2 Do_GUI`** → `XX_gui::Do_GUI` | **первый элемент UI игры**; сцена всё ещё открыта |
| 6 | `#58 Do_WindowStateButtons`, `#5 Do_MouseState` | 2D-элементы окна и курсор |
| 7 | `#70 Do_EndAndPresent` → `Command COVA=1` | **ничего** |
| 8 | `#64 Present` → `Aco_DX8_PresentChannel::CallChannel` | `EndScene()` → `Present()`, при `D3DERR_DEVICELOST` → `ResetDevice()` |

Ответ на вопрос §7.1 «где 3D нарисовано, а UI ещё впереди»:

- **D3D-границы, отделяющей 3D от HUD, не существует.** Между последним 3D-объектом
  (`Do_RenderPlayerCarReflection`/`Do_RenderRoad`/…), пост-обработкой и первым элементом HUD
  сцена не закрывается.
- Канальная граница — **вызов `XX_gui::Do_GUI` (`XX_StartHere #2`)** внутри `Do_Gameplay`.
  Он идёт после `Do_RenderGameWorld` и после пост-обработки мира, и до `XX_WindowStateButtons`.
- D3D-граница, доступная без вмешательства в граф, — **`EndScene` канала `Present`**. Он
  гарантированно последний в кадре, после HUD и после `Do_ScreenEffect`, и вызывается ровно
  раз на показанный кадр. Это то, на чём уже стоит оверлей плагина
  (`framework/present_channel.cxx` + `hk_end_scene`).

Практический вывод для контракта §3 плана: **`on_frame` с «после сцены, до HUD» в этой сборке
не выражается одной точкой без правки графа.** Если нужен именно «между миром и HUD»,
единственный честный кандидат — обёртка канала `XX_gui::Do_GUI` (он `ChannelCaller`, то есть
цель для `channel_shim`), при этом:
- сцена в этот момент **открыта** (рисовать можно);
- активен back buffer (при `PostProcessorID=0` — всегда; при `>0` панель уже вернула back buffer);
- depth-буфер на месте (HUD пользуется `Clear Z Buffer` сам, `XX_WindowStateButtons #1`);
- всё, что нарисует скрипт, окажется **под** HUD игры, но **поверх** мира и пост-эффектов;
- **после** HUD в `Do_Gameplay` идёт ещё один экранный шаг: `Do_ScreenEffect #6162`
  (Color Correction / Negative через `Command 'Copy backbuffer'`). Он копирует уже готовый
  кадр в текстуру и рисует полноэкранный квад, то есть **перекрывает** всё, что нарисовано
  раньше, включая пользовательский draw. Отдельный инстанс `Do_ScreenEffect #7050`
  (Outline / Painting по `Options::PostProcessorID`) живёт в другой ветке и включается только
  через опции.

Альтернатива, не требующая правки графа и уже реализованная: точка `EndScene` канала `Present`.
Она даёт «поверх всего, включая HUD», что для HUD-скриптов и есть желаемое, но
«между миром и HUD» она не является.

---

## 4. §7.2 Активное устройство

| Факт | Где искать | Чем подтверждается | Где срабатывает | Ограничение / открытый вопрос |
|---|---|---|---|---|
| Владелец устройства — канал `DirectGraphicsChannel` | `E2D1C95B-…`, RVA `0x33F0` (`CreateD3D`), поле `+0x80` | декомпиляция; единственный импорт `d3d9.dll` (`Direct3DCreate9`) во всей игре | всегда, одно устройство на процесс в штатном режиме | `SetFullScreenDeviceMode` пересоздаёт устройство через `CreateDevice`, а не `Reset` |
| Аксессор | RVA `0x1FD0` `GetDirect3dDevice`, слот 20 vtable | `mov eax,[ecx+0x80]`, при нуле `vt[51]` | из любого канала | сам вызывает `CheckDeviceRestore` (побочный эффект — попытка `Reset`) |
| Указатель как аргумент | нигде | `BeginScene/EndScene/Clear/Draw*` берут его из `+0x80` каждый раз | — | в графе нет канала, который передавал бы устройство аргументом |
| Поток | `EngineLoop` | `reversing-journal-engine.md` §4.1 + все потребители без локов | главный поток | — |
| Флаги создания | `CreateD3D` | `MIXED` (0x80) при `D3DDEVCAPS_HWTRANSFORMANDLIGHT`, иначе `SOFTWARE` (0x20) | один раз на создание | **`PUREDEVICE` нет** → `Get*` разрешены |
| Интерфейс | `Direct3DCreate9(32)` | `IDirect3D9`, не Ex | — | `D3D9Ex` в игре не используется |
| `nullptr` | все потребители | проверяют результат `GetDirect3dDevice` | при потере устройства / до создания | — |
| Смена устройства | `SetFullScreenDeviceMode` RVA `0x25F0` | зовёт `CreateDevice` заново | смена оконный/полноэкранный | `bind_device` увидит новое устройство; старый указатель недействителен |
| `Reset` | `ResetDevice` RVA `0x12D0` | полная последовательность в §2.4 | ресайз окна, `SetMultiSampleCount`, восстановление после потери | при неудаче — пересоздание устройства |
| Потеря | `CheckDeviceRestore` RVA `0x2000` | ленивый, ≤1 раза в секунду, только если окно активно | первый `GetDirect3dDevice`/`Present` после потери | failed `Reset` штатно не воспроизводился |

**Сопоставление с устройством плагина.** Ожидаемые совпадения: `g_bound_device` из
`hk_create_device` == `*(void**)(dg + 0x80)` в любом кадре, где игра рисует; после
`SetFullScreenDeviceMode` — новое устройство в обеих точках; после `Reset` — тот же указатель
(у `IDirect3DDevice9` при `Reset` объект сохраняется). Это и есть проверка §7.2, которую
надо снять в игре (см. §9).

**Как получить указатель без вызова канала с побочным эффектом.** Рекомендуемый порядок:

1. Если плагин уже привязан (`g_bound_device != nullptr`) — использовать его. Ничего не звать.
2. Иначе — `EngineInterface::GetUniqueChannel(GUID, nullptr)` (слот 17) и чтение `+0x80`.
   Побочный эффект возможен только если канала ещё нет (тогда он создаётся; для
   `DirectGraphicsChannel` это ровно то, что движок сделал бы сам).
3. Если нужна гарантия «только чтение» — обойти `uniqueChannels_` (`engine+0x04`, слоты 16/18)
   и сравнить GUID типа.

**Чего делать нельзя:** звать `EngineControl::GetEngineControlInstance` (это фабрика, создаёт
второй пустой `EngineControl`) и звать `EngineInterfaceExt::GetQ3DStartGroup` (грузит группу с
диска). Оба факта уже записаны в `reversing-journal-boot.md` §1.1/§1.3.

---

## 5. §7.3 Два объекта и точки перехвата

### 5.1 Путь отрисовки: три уровня и один draw

```
Aco_DX8_ObjectChannel::CallChannel            (10C20C0A, RVA 0x12B0)
  world = GetObjectMatrix()                                     // vt[19]
  if (type != 3D Object || !visible || visible->GetFloat() >= 1.0) {
      dev = dg->GetDirect3dDevice();
      dev->SetTransform(D3DTS_WORLD, &world);                   // dev vt[44]
      if (!cullFull || dg->CheckAABBVisible(aabbMin, aabbMax)) {// dg  vt[53]
          for (i = 2; i < ChildCount; i++)                      // 0,1 — порты
              if (child->type == Surface) {
                  child->SetWorldMatrix(world);                  // Surface vt[59]
                  child->DrawSurface();                          // Surface vt[19]
              }
          for (i = 2; i < ChildCount; i++)
              if (child->type == Surface) {
                  child->SetWorldMatrix(world);
                  child->DrawTransparentSurface();               // Surface vt[21]
              }
      }
  }
```

`DrawSurfaces` (RVA `0x14C0`) и `DrawTransparentSurfaces` (RVA `0x1610`) — те же два цикла
по отдельности, экспортированы; `CallChannel` делает оба подряд. Константы сравнения типов:
`10C20C0A-7A55-4084-8676-95E5699BCEC2` (`3D Object`) в `0x100040D0` и
`3237CF29-DB73-47D8-B4B9-A6CE2E1E60F1` (`Surface`) в `0x10004110`. Сравнение идёт с полем
`ChannelType+0x60` — **базовым** GUID типа, а не собственным (`+0x50`). Проверено по импортам:
`ShaderSurface` (`FB68CC7D`) импортирует конструктор и `CallChannel` из `3237CF29`, то есть
наследник `Aco_DX8_SurfaceChannel`, и его рисует тот же слот 19/21; `HLSLObject` (`F31897FC`)
импортирует конструктор из `21A8923D`, то есть наследник `Aco_DX8_ObjectDataChannel`.
Практическое следствие: подписка на `Surface` ловит и шейдерные поверхности, а подписка на
`3D Object` видит объект, у которого «поверхность» — `ShaderSurface` (так устроен
`HugeGround11 #3416`: 0 детей-`Surface`, вместо них `ShaderSurface #4654 'Ocean Waves Shader'`).

```
Aco_DX8_SurfaceChannel::DrawSurface            (3237CF29, RVA 0x1810)  vt[19]
  if (!byte[132 /* transparent */]) { dg->SetRenderState(27 ALPHABLENDENABLE, 0); DoDrawSurface(true); }

Aco_DX8_SurfaceChannel::DrawTransparentSurface (RVA 0x2070)             vt[21]
  if (byte[132]) {
      dg->SetRenderState(27 ALPHABLENDENABLE, 1);
      dg->SetRenderState(19 SRCBLEND,  +0x88);
      dg->SetRenderState(20 DESTBLEND, +0x8C);
      if (byte[500 /* alpha reject */]) { ALPHATESTENABLE(15)=1; ALPHAREF(24)= +0x1F8; }
      DoDrawSurface(true);                                           // vt[20]
      if (byte[500]) ALPHATESTENABLE(15)=0;
  }

Aco_DX8_SurfaceChannel::DoDrawSurface(bool restore)   (RVA 0x1BC0)      vt[20]
  if (type != Surface || !visible || visible >= 1.0) {
    if (byte[537 /* smart surface */]) DrawSmartSurface();
    else if (dev && byte[133]) {
        SetRenderState(7  ZENABLE,       GetCheckDepthBuffer());     // local ZBWR
        SetRenderState(14 ZWRITEENABLE,  GetWriteDepthBuffer());     // local !ZBUF
        n = min(7, GetChildLinkPositionCount(port 2));               // текстурные стадии
        SetRenderState(195 DEPTHBIAS, *(int*)(this+0x1B0));          // ZBI2
        for (i = 0; i < n; i++) {
            tex = GetChildFromLinkPosition(port 2, i);
            if (tex) {
                SetTextureStageState(i, 1  COLOROP,   …); SetTextureStageState(i, 2  COLORARG1, …);
                SetTextureStageState(i, 3  COLORARG2, …); SetTextureStageState(i, 4  ALPHAOP,   …);
                SetTextureStageState(i, 5  ALPHAARG1, …); SetTextureStageState(i, 6  ALPHAARG2, …);
                SetTextureStageState(i, 11 TEXCOORDINDEX, …);
                SetRenderState(128 + i /* WRAP */, …);
                SetSamplerState(i, 1 ADDRESSU, …); SetSamplerState(i, 2 ADDRESSV, …);
                tex->SetTexture(i);                                   // Texture vt[20]
            } else { SetTextureStageState(i, 1, 1); dev->SetTexture(i, NULL); }
        }
        // порядок в коде именно такой: текстуры → материал → геометрия
        material = GetChild(1);                                       // порт 1
        if (material) {
            if (material->baseguid == MaterialGUID) material->vt[17]();  // Material::SetMaterial
            else                                    material->CallChannel();
        }
        geometry = GetChild(0);                                       // порт 0
        if (geometry) {
            if (geometry->vt[51]()) {                                 // у 3D ObjectData — GetVertexColorUse
                SetRenderState(145 DIFFUSEMATERIALSOURCE, 1);
                SetRenderState(141 COLORVERTEX, 1);
                SetRenderState(137 LIGHTING, 0);
                if (byte[508]) SetRenderState(137, 0);
            }
            geometry->vt[67](worldMatrix);                            // ← смысл слота не установлен, см. §9.3
            if (!byte[538]) geometry->CallChannel();                  // StreamVertexData → DRAW
            if (вершинные цвета были) { вернуть 145/141/137 }
        }
        if (restore) { снять текстуры стадий и ZBIAS }
    }
  }
```

```
Aco_DX8_ObjectDataChannel::StreamVertexData     (21A8923D, RVA 0x3920)   vt[22]
  dev = dg->GetDirect3dDevice();
  if (CheckRenderCount()) { if (!SetDataToStream(0)) { if (!byte[400]) return; } }
  else {
      if (!GetIfObjectIsVisible()) { if (!byte[400]) return; }
      else {
          dev->SetFVF(fvf);                                        // dev vt[89]
          dev->SetStreamSource(0, vb, 0, stride);                  // dev vt[100]
          dev->SetIndices(ib);                                     // dev vt[104]
      }
  }
  switch (polygonType) {                                          // POCO/POTY канала
      case 1: dev->DrawPrimitive(D3DPT_POINTLIST, 0, n);                              // vt[81]
      case 2: dev->DrawIndexedPrimitive(D3DPT_LINELIST,      0,0,vcount,0, icount/2); // vt[82]
      case 3: dev->DrawIndexedPrimitive(D3DPT_LINESTRIP,     0,0,vcount,0, icount-1);
      case 4: dev->DrawIndexedPrimitive(D3DPT_TRIANGLELIST,  0,0,vcount,0, icount/3);
  }
```

**Уровень гранулярности draw'а:** один вызов `DrawPrimitive/DrawIndexedPrimitive` на
**поверхность**, и до двух на поверхность за кадр (opaque-проход и transparent-проход, если
`SUTR=1`). Никакой батчинг поверхностей внутри объекта не делается: у объекта с 15
поверхностями — 15 (или больше) draw'ов.

### 5.2 Дорога (`Do_RenderRoad`, шаг 31, канал `#523`)

```
#523 Do_RenderRoad
 └ port0 #6240 If  (XX_WindowState::RoadVisible?)
    └ port1 #144 ChannelCaller 'Do_RenderRoadSurface'
       └ port0 #184 ChannelCaller
          └ port0 #158 'Lvl7_ExtruderRoadSurface'
             ├ port0 #216 'Do_CalculateCirclePoints'    (обновление профиля, если UpdateRoadThisFrame?)
             └ port0 #7477 3D Object 'ZZRoadSurfaceWhite'
                ├ port0 #160 Motion
                └ port2 #7485 Surface 'Surface'
                   ├ port0 #2073 ChannelSwitch (по StartGroup::Detail → SavedConstants::RenderDetail)
                   │        [0] #2071 Tune_Wall  (LowDetail,  1200 v / 4788 i)
                   │        [1] #2132 Tune_Wall  (MedDetail,  4500 v / 17988 i)
                   │        [2] #181  Tune_Wall 'RoadSurface' (HiDetail, 6900 v / 27588 i)
                   ├ port1 #7480 Material
                   └ port2 #5674 Texture 'WhiteSquare64.jpg' (встроенный JPEG, 64×64, 691 Б)
```

| Что | Значение |
|---|---|
| 3D Object | `Render/Render_IndustrialTunnel.cgr #7477 'ZZRoadSurfaceWhite'` |
| Surface | `#7485` — ровно одна, прямой ребёнок порта 2 |
| Геометрия | `Tune_Wall` через `ChannelSwitch` (3 уровня детализации) |
| Материал | `#7480`: `MATV = (0,0,0,0.9),(1,1,1,0),(0,0,0,0),(1,1,1,0),20`, `MATF=0.52549`, `MADA=1.0` |
| Текстура | `#5674 'WhiteSquare64.jpg'`, 64×64 (белый квадрат — цвет приходит из вершин) |
| Состояния `#7485` | `SUTR=1` (transparent-проход), `SUSB=5`/`SUDB=6` (SRCBLEND=SRCALPHA, DESTBLEND=INVSRCALPHA), `ZBUF=0` и `ZBWR=1` (локально запрошены Z-тест и Z-запись, см. §11.4), `ZBI2=0`, `ALPR=0`, `ALRF=8`, `ALPL=1` |
| Draw'ов на кадр | 1 (только transparent-проход, т.к. `SUTR=1`) |

Отдельно: **обочины, разметка и стены тоннеля не входят в `Do_RenderRoad`.** Они в шагах
20 (`Do_LaneLines`: 5 объектов, по одной `Surface`, каждая через `Tune_Wall`) и
23 (`Do_ShoulderLines`: `SolidPipe_Rail` #5713 и `SolidPipe` #6423, по 2 `Surface`), 30
(`Do_RenderRoadclif`: `CliffWall` #6916, `CliffwallDistant_LowDetail` #7047,
`CliffWall_Distant_ToFinish` #5053, `CliffWall_Pastel*`). `Do_RenderRoadSupports #4400` —
**пустой `ChannelCaller`**, опор в этом кадре нет.

Неожиданный побочный результат: один `Tune_Wall` рисуется **вообще без `3D Object` и
`Surface`** — `#5067 'RoadCliffExtended'` вызывается напрямую из `Do_RenderRoadclif`. Значит
«все 3D-объекты идут через `3D Object`» — неверно, и подписка только на `3D Object` пропустит
такие каналы.

### 5.3 Машина игрока (`Do_RenderPlayer`, шаг 34, канал `#519`)

`#519` — **импорт-заглушка** `EXT → RenderCommon.cgr::Do_RenderPlayer`. В `RenderCommon.cgr`
каналов с этим именем **три**: `#1`, `#273`, `#1898`:

- `#1` → `#484` → `#273` → `Do_PrepareVisualizationArray` + `Do_RenderStaticPlayerCar` — корпус;
- `#273` → `Do_RenderStaticPlayerCar` → `If NotFlashVideo?` → `Actors/PlayerCar.cgr::Do_Render #154`;
- `#1898` → ховерборд/человечек (аватар), не корпус.

`Actors/PlayerCar.cgr #154` выбирает корпус по `PlayerCarType` (`ChannelSwitch #188` по
`SpecialPurpose::isMechMode`), 16 взаимоисключающих ветвей:

| case | цель | 3D Object | Surface | текстура (пример) |
|---:|---|---:|---:|---|
| 0 | `PlayerCar_Rocket2::Do_Render #433` | 13 | 15 | `RocketLightingMap.tga` |
| 1 | `PlayerCar_Skinny::Do_Render #74` | 4 | 4 | нет |
| 2 | `RenderCommon::Do_RenderBeatmobile #2870` | 9 | 9 | нет |
| 3 | `RenderCommon::Do_RenderPlayerSlug` — **такого канала нет** | 0 | 0 | мёртвая ветка |
| 4 | `PlayerCar_Ovol::Do_Render #74` | 9 | 36 | `Box01LightingMap.tga` |
| 5 | `PlayerCar_Sword::Do_Render #74` | 10 | 26 | `Ship01LightingMap.tga` |
| 6 | `PlayerCar_Rocket::Do_Render #74` | 13 | 30 | `RocketLightingMap.tga` |
| 7 | `PlayerCar_DragWarp::Do_Render #74` | 11 | 13 | `Drag-warpLightingMap.tga` |
| 8 | `PlayerCar_Sword2::Do_Render #357` | 10 | 13 | `PointmanProLightingMap.tga` |
| 9 | `PlayerCar_Sword3::Do_Render #357` | 10 | 13 | `Ship02LightingMap.tga` |
| 10 | `PlayerCar_Ovol2::Do_Render #76` | 9 | 18 | `PusherEliteLightingMap.tga` |
| 11 | `PlayerCar_Boomer::Do_Render #74` | 17 | 29 | `BoomerLightmapLightingMap.tga` |
| 12 | `PlayerCar_Vegas::Do_Render #338` | 10 | 11 | `VegasLightingMap.tga` |
| 13 | `PlayerCar_Boomer2::Do_Render #386` | 18 | 20 | `DoubleVisionProLightingMap.tga` |
| 14 | `PlayerCar_RocketPro::Do_Render #433` | 16 | 21 | `ShellLightingMap.tga` + 2 |
| 15 | `PlayerCar_EraserElite::Do_Render #74` | 11 | 16 | `engine_eraser_elite_copyLightingMap.tga` + 1 |

Итого из шага 34 достижимо **159 `3D Object` / 291 `Surface`, из них 29 прозрачных**;
156 объектов уникальны (сумма по веткам 170: у case 2/11/13 общие 7 каналов `Tune_Thruster`),
плюс 3 объекта Portal Mode из `PlayerCar_Sword.cgr` (`#357 PortalGun.3ds`, `#566
PortalGun_2_Open.3ds`, `#616 SurferBoard.3ds`).

**Две поправки к прежним предположениям плана и render-журнала:**

- **`Tune_Car` в кадре игрока не участвует вообще.** Оба инстанса `Tune_Car` в проекте лежат в
  `RenderCommon.cgr` и относятся к трафику; корпус игрока — обычные `3D Object` с геометрией
  `3D ObjectData`. То есть §7.3 плана («корпус машины — `Tune_Car`») исходит из неверного
  предположения: тип канала для машины — `3D Object`/`3D ObjectData`, а не `Tune_Car`.
- **Корпус — не один объект, а switch по персонажу**: 16 взаимоисключающих ветвей, каждая со
  своим набором групп `Actors/PlayerCar_*.cgr`. Стабильного «индекса объекта машины» не
  существует; идентифицировать надо пару (группа, ветка) либо ловить слот `DrawSurfaces`
  у всех объектов, которые рисуются в шаге 34.

Мёртвые ветки в этом же месте: `case 3` ссылается на `RenderCommon::Do_RenderPlayerSlug`,
которого нет ни в одной группе; `Do_RenderHitCarHusk` (#2070) ведёт в `TrafficHusks::Do_Render`
(#22), у которого детей нет, хотя живой `3D Object #13 'TrafficHusk'` в группе есть — он висит
под `#119 If` без родителей; `Do_RenderPlayerShadow` (#1282) ведёт в
`RenderCommon::Do_RenderPlayerDropShadow` → `#1969 'ShadowRoadester'`, пустой `ChannelCaller`.

Состав корпуса (пример, case 0 — Rocket2): `#1 Rocket2_StaticFront` с тремя `Surface`
(`Cockpit`, `CanopyFlatColorPart`, `Cockpit`), далее по четыре турбины сверху/слева/справа —
каждая объект с одной `Surface`. У Ovol/Sword/Boomer поверхностей больше, потому что
`3D Object --port2--> ChannelSwitch(NormalLightmaps?) --> Surface(Black | White)` — два-четыре
варианта лайтмапы на объект.

Свойства корпуса:

- **Материал render states не несёт** — только `MATV` (17 float), `MATF`, `MADA`.
  Все состояния задаёт `Surface`.
- Типичный набор состояний корпуса: `SUTR=0`, `blend=0/0`, `ZBUF=0`, `ZBWR=1`, `ZBI2=0`,
  `ALPR=0`, `ALRF=8`, `ALPL=1`.
- Прозрачные поверхности есть только у Boomer/Boomer2 (аддитивные панели
  `SUSB=2`(ONE)/`SUDB=4`(INVSRCCOLOR) или `1`(ZERO)/`3`(SRCCOLOR)) и у 7 `Tune_Thruster`
  (`5/6` = SRCALPHA/INVSRCALPHA с `ZBI2 = -0.0`). У Rocket/Rocket2/Ovol/Sword/Vegas/
  DragWarp/EraserElite/Skinny прозрачных поверхностей в корпусе нет.

**Две ловушки идентификации, обе реальные:**

1. **Импорт по имени при дубликатах.** `#519` ссылается на имя `Do_RenderPlayer`, а в
   `RenderCommon.cgr` их три. Какое выберет игра — решает `A3d_ChannelGroup::GetChannel(name)`.
   Тот же класс проблемы — у `XX_StartHere #111`, который импортирует `Do` из `RenderCommon.cgr`,
   где **девять** каналов `Do` (`#0` пустой, `#3668`, `#3713`, `#3836`, `#3882`, `#4007`,
   `#4053`, `#4178`, `#4224`). Для хендла `object_ch(group, name_or_index)` это прямое
   требование: **индекс обязателен там, где имя не уникально**, иначе API повторит ошибку игры.
2. **`Surface` за свитчем.** У машины `3D Object` → `ChannelSwitch` → `Surface`, поэтому
   «число детей-поверхностей» не равно «число поверхностей объекта»; для объекта с
   `ChannelSwitch` надо либо разворачивать свитч, либо считать «один draw на выбранную ветку».

### 5.4 Точки перехвата: слоты, ABI, прототипы

> Проверенные адреса вызовов и пригодность слотов для штатного прохода
> приведены в [§10.2](#102-объект-поверхность-и-геометрия).

Все методы — `__thiscall` (указатель объекта в `ecx`, стек чистит вызываемый; аргументов нет,
кроме отмеченных). Значит для детура/шима пригоден тип без аргументов и с `ret` (или `ret 4`
для `DoDrawSurface`).

| Точка | Модуль, RVA | Слот | Прототип | Вызывающее место | Что оборачивает |
|---|---|---:|---|---|---|
| `3D Object::DrawSurfaces` | `10C20C0A` `0x14C0` | **17** (`+0x44`) | `void __thiscall (A3d_Channel*)` | `CallChannel` `0x100015EE` (косвенный `call [vt+0x4C]`) | все непрозрачные поверхности одного объекта |
| `3D Object::DrawTransparentSurfaces` | `10C20C0A` `0x1610` | **18** (`+0x48`) | то же | `CallChannel` `0x10001461` | все прозрачные поверхности одного объекта |
| `3D Object::CallChannel` | `10C20C0A` `0x12B0` | 1 | то же | граф (слот 1) | оба прохода + `SetTransform(WORLD)` + отсечение |
| `Surface::DrawSurface` | `3237CF29` `0x1810` | **19** (`+0x4C`) | то же | цикл `3D Object` (тот же `call [vt+0x4C]`) | одна поверхность, opaque-проход |
| `Surface::DoDrawSurface` | `3237CF29` `0x1BC0` | **20** (`+0x50`) | `void __thiscall (Surface*, bool restore)` — **`ret 4`** | `DrawSurface` `0x10001845` и `DrawTransparentSurface` `0x100020FE`, оба с `1` | тело: стейты → текстуры → геометрия → материал |
| `Surface::DrawTransparentSurface` | `3237CF29` `0x2070` | **21** (`+0x54`) | `void __thiscall (Surface*)` | цикл `3D Object` (`call [vt+0x54]`) | одна поверхность, transparent-проход |
| `Surface::SetWorldMatrix` | `3237CF29` `0x3390` | 59 (`+0xEC`) | `void __thiscall (Surface*, D3DXMATRIX by value)` | циклы `3D Object` (`0x100015E4`, `0x10001456`) | матрица объекта на поверхность |
| `ObjectData::StreamVertexData` | `21A8923D` `0x3920` | **22** (`+0x58`) | `void __thiscall (ObjectData*)` | `ObjectData::CallChannel` `0x10001987` | `SetFVF` + `SetStreamSource` + `SetIndices` + draw |
| `ObjectData::CallChannel` | `21A8923D` `0x1950` | 1 | то же | `Surface::DoDrawSurface` `0x10001F2C` (ребёнок порта 0) | кэш world-матрицы + `StreamVertexData` |
| геометрия, слот 67 | `ObjectData`/`Tune_*` | 67 | `void __thiscall (…, D3DXMATRIX)` | `Surface::DoDrawSurface` `0x10001F17` | не установлено (см. §9.3) |
| `ObjectData::StreamTextureMatrices` | `21A8923D` `0x5BF0` | 23 | `void __thiscall (ObjectData*)` | — (в игровом кадре не вызывается) | текстурные матрицы |
| `ObjectData::CreateVertexBuffer` | `21A8923D` `0x1BC0` | 24 | `bool __thiscall (ObjectData*)` | `CallChannel`/горячая замена | создание VB/IB, пересчёт FVF и stride |
| `Texture::SetTexture` | `BC052C38` `0x1FD0` | **20** (`+0x50`) | `void __thiscall (Texture*, int stage)` | `Surface::DoDrawSurface` `0x10001DE5` | привязка текстуры к стадии |
| `Material::SetMaterial` | `376A9C13` `0x1160` | **17** (`+0x44`) | `void __thiscall (Material*)` | `Surface::DoDrawSurface` `0x10001E92` | `dev->SetMaterial(&this->+0x7C)` |
| `Material::CallChannel` | `376A9C13` `0x1D40` | 1 | то же | `Surface::DoDrawSurface` `0x10001E9A` (если ребёнок порта 1 — не `Material`-тип) | `SetMaterial` + `SPECULARENABLE` + `TEXTUREFACTOR` |

Пригодность:

- **`3D Object` (17/18) — самая дешёвая точка уровня объекта**: одна обёртка на объект, внутри
  уже `SetTransform(WORLD)`, и оба прохода разделены. Для дороги это `#7477` (1 вызов
  `DrawTransparentSurfaces` на кадр); для машины — до 18 объектов × 1–2 вызова.
- **`Surface` (19/21) — точка уровня поверхности**: больше вызовов (291 поверхность у машины),
  зато `StateStack` живёт ровно вокруг одного draw'а и не задевает соседние поверхности того же
  объекта. Для «настроить один объект» предпочтительнее `3D Object`, для «настроить одну
  поверхность» — `Surface`.
- **`ObjectData::StreamVertexData` (22)** — точка, где уже выставлены FVF/стрим/индексы и
  вызывается draw. Это лучшее место, чтобы поставить **свой** VS/PS (всё для draw готово), но
  хуже как «граница объекта»: один геометрический канал может рисоваться несколькими
  поверхностями (например `ChannelSwitch` на геометрию).
- **`Texture::SetTexture` (20)** — точка «привязать свою текстуру вместо штатной», но она
  вызывается и из пост-эффектов.

Сводка по кандидатам в формате §7.6 плана:

| Факт или кандидат | Где искать | Чем подтверждается | Где срабатывает | Ограничение / открытый вопрос |
|---|---|---|---|---|
| Слот 17 `3D Object::DrawSurfaces` | `10C20C0A` RVA `0x14C0`, `+0x44` | vtable-дамп + декомпиляция `CallChannel` (вызов на `0x100015EE`) | геймплей, поток движка, 1 вызов на объект с непрозрачными поверхностями | не покрывает объекты, которые рисуются мимо `3D Object` (напр. `Tune_Wall #5067`) |
| Слот 18 `3D Object::DrawTransparentSurfaces` | `10C20C0A` RVA `0x1610`, `+0x48` | там же (`0x10001461`) | там же, только если `SUTR=1` | на объектах без прозрачных поверхностей вызова нет |
| Слот 19 `Surface::DrawSurface` | `3237CF29` RVA `0x1810`, `+0x4C` | vtable + декомпиляция | 1 вызов на непрозрачную поверхность; за `RenderNormal` ~848 | вызовов столько же, сколько поверхностей (до 291 на машину) |
| Слот 21 `Surface::DrawTransparentSurface` | `3237CF29` RVA `0x2070`, `+0x54` | vtable + декомпиляция | 1 вызов на прозрачную поверхность; ~149 за кадр | то же |
| Слот 22 `ObjectData::StreamVertexData` | `21A8923D` RVA `0x3920`, `+0x58` | vtable + декомпиляция `CallChannel` (`0x10001987`) | 1 вызов на геометрию перед draw | у производных типов может быть переопределён (`Tune_*` рисуют своим `CallChannel`); лучшая точка для своего VS/PS, худшая — для границы объекта |
| Слот 20 `Texture::SetTexture` | `BC052C38` RVA `0x1FD0`, `+0x50` | vtable + вызов из `DoDrawSurface` (`0x10001DE5`) | на каждую текстурную стадию каждой поверхности | вызывается и пост-эффектами; не различает объекты |

### 5.5 Что известно о состояниях до завершения draw

Последовательность для одной поверхности (всё через кэширующие обёртки `dg`):

1. `ALPHABLENDENABLE` (27) — `0` для opaque, `1` + `SRCBLEND`/`DESTBLEND` для transparent.
2. `ZENABLE` (7) и `ZWRITEENABLE` (14) берутся из аксессоров Surface.
   Для локальных настроек это `ZBWR` и `!ZBUF` соответственно (§11.4).
   `DEPTHBIAS` (195) = `ZBI2`.
3. Для каждой из n стадий (n = число детей порта 2, ≤ 7): `COLOROP/COLORARG1/COLORARG2/
   ALPHAOP/ALPHAARG1/ALPHAARG2/TEXCOORDINDEX` (texture-stage), `D3DRS_WRAP0+i`, `ADDRESSU/V`
   (sampler), затем `Texture::SetTexture(i)`.
4. `SetTransform(WORLD)` — уже сделан вызывающим `3D Object`.
5. **Материал** (ребёнок порта 1): `SetMaterial` (`vt[17]`) либо `CallChannel` для производных
   типов; `Material::CallChannel` дополнительно ставит `SPECULARENABLE`, `DIFFUSEMATERIALSOURCE`/
   `COLORVERTEX`/`LIGHTING` (если геометрия использует вершинные цвета) и `TEXTUREFACTOR`.
6. **Геометрия** (ребёнок порта 0): `vt[67](worldMatrix)`, затем `CallChannel` →
   `SetFVF`, `SetStreamSource`, `SetIndices`, draw.
7. При `restore` — снятие текстур/`ZBIAS`.

**Кэш поверх COM — главный риск для скрипта.** Если скрипт поставит `ZENABLE=0` напрямую на
устройстве и не вернёт прежнее значение, кэш `dg` продолжит считать, что там `1`; следующая
поверхность, у которой Z-тест включён, не позовёт `SetRenderState` (значение «совпало»), и она будет нарисована
без z-теста. Это ровно тот класс поломки, который не падает и не выглядит ошибкой.

### 5.6 Прозрачность: две петли на объект, глобальной фазы нет

**Прозрачность — свойство `Surface`, не `3D Object`.** У `3D Object` есть только `OBUC`
(1 байт; значение 1 у 14 объектов во всём проекте), `OBMI`/`OBMA` (min/max bbox, у дороги
нули) и изредка `CHTM=01`. Параметра «Transparent»/«AlphaBlend» у него нет.

У `Surface` прозрачность задают три поля, и их смысл подтверждается статистикой по всему
проекту (2543 поверхности):

| поле | чанк | смысл | статистика |
|---|---|---|---|
| `SUTR` | bool | «прозрачная поверхность» | 1328 из 2543 = 1 |
| `SUSB`/`SUDB` | `D3DBLEND` | `SRCBLEND`/`DESTBLEND` | пары: `5/6` ×539, `1/3` ×505, `2/4` ×128, `6/5` ×97, `2/2` ×49, `3/4` ×10 |
| `ALPR` / `ALRF` | bool / value | alpha-reject test / value | **`ALPR=0` у всех 2543** (мёртвое), `ALRF=8` |
| `ALPL` | bool | «prelight без света» | `=1` у всех |

Доказательство, что `SUTR` и есть «прозрачная»: пара `(SUSB,SUDB)=(0,0)` встречается **только**
при `SUTR=0` (611 поверхностей), а все 1328 `SUTR=1` имеют реальную пару блендинга.

**Две петли — внутри объекта, а не в кадре.** `3D Object::CallChannel` сначала обходит все
поверхности и зовёт `DrawSurface` (opaque), затем снова все и зовёт `DrawTransparentSurface`.
Глобальной фазы «сначала все opaque, потом все transparent» **нет**: порядок между объектами
задаёт только порядок 49 шагов. Практическое следствие: прозрачная дорога (`SUTR=1`, шаг 31)
блендится раньше, чем рисуются непрозрачные объекты шагов 32–48, — и это нормальное поведение
игры, а не ошибка.

Масштаб для оценки цены: за один `RenderNormal` проходит **997 поверхностей, из них 149
прозрачных** (с учётом повторов шагов 4 и 28); в корпусе машины — 291 поверхность, 29
прозрачных.

### 5.7 Идентификация экземпляров и время жизни

| Событие | Что происходит с хендлом |
|---|---|
| старт трека | пул `Renderer` **выгружается и грузится заново** (`XX_StartHere #85 RemoveGroup` + `#102 LoadChannelGroup`), то есть все объекты сцены — новые |
| смена персонажа | меняется ветка `PlayerCarType` — другой набор групп `Actors/PlayerCar_*` |
| смена режима Normal/Minimalist | меняется ветка `RenderNormal`/`RenderMinimalist` (`IfElse` по `MinimalDetails?`) — часть объектов не рисуется вообще |
| выход в меню | группа отрисовки выгружается; `Present` переезжает в другую группу |
| `Reset` устройства | объекты живы, ресурсы (VB/IB/текстуры) пересоздаются через `InvalidateDeviceObjects` |

Для хендла это значит: **привязка обязана жить по поколению группы** (как `channel_ref`) и
переразрешаться после выгрузки/загрузки пула `Renderer`. Указатель на `A3d_Channel*` в
динамическую группу живёт меньше сессии (см. `reversing-journal-boot.md` §6.1 — тот же вывод
уже записан для vtable-шимов).

### 5.8 Чего в §7.3 не хватает

- **Отражение машины** (`#6949 Do_RenderPlayerCarReflection`) рисуется **без RenderTexture** —
  отдельной копии объекта в отражении в графе нет, это та же геометрия с другой камерой.
  Отличие только в матрице: `Set PlayerMotionParent (reflectio)` собирает `Motion` с
  `Y = A − PlayerCar::ReflectionHeighOffset`. Достижимо **157 объектов / 261 поверхность /
  29 прозрачных** — то есть почти весь корпус повторно, вторым проходом.
  Значит «отдельный draw того же объекта в отражении» = второй вызов того же канала в том же
  кадре; при подписке на `3D Object` это будет **второй колбэк на кадр** для тех же объектов.
- **Тени**: `StencilShadow` (9 инстансов), `FastShaderStencilShadowObject` (4),
  `SoftwareStencilShadowObject` (14) в обходе кадра не встретились ни разу, а
  `Do_RenderPlayerShadow` ведёт в `RenderCommon::Do_RenderPlayerDropShadow`. То есть
  стенсил-тени в этом кадре либо не исполняются, либо лежат в ветке, которую обход не развернул.
  Это надо либо добить по графу, либо проверить замером.
- **`Start3DScene`** (5 инстансов в `PlayerCar_*#36`) — канал-композит: он создаёт по GUID
  `GoFullScreen`, `ClearScreen` (с тремя `Value`-детьми), при необходимости `UserInput`,
  зовёт `ClearScreen::CallChannel()` и потом детей порта 0. Родителей у этих пяти инстансов нет;
  в кадре они не исполняются. Это **не** альтернативный `BeginScene`.
- Точное число draw'ов на кадр по всей сцене не посчитано; для оценки цены нужен замер
  (счётчик в хуке `DrawIndexedPrimitive`).

### 5.9 Инвентарь группы `Render_IndustrialTunnel.cgr`

7885 каналов (поле `CHCO` = 8037 — это следующий свободный индекс, то есть в нумерации есть
дыры; потерь разбора 38 байт).

| тип | шт. | тип | шт. |
|---|---:|---|---:|
| `ChannelSwitch` | 181 | `Surface` | 138 |
| `3D Object` | 116 | `Material` | 99 |
| `Texture` | 80 | `Primitive` | 64 |
| `Tune_Wall` | 44 | `3D ObjectData` | 37 |
| `RenderTexture` | 18 | `HLSLObject` | 16 |
| `ShaderSurface` | 6 | `Tune_Forest` | 5 |
| `Tune_Thruster` | 1 | `Tune_Car` | **0** |
| `CubeTexture` | 1 | `CustomGeometry` / `MorphObject` | 1 / 1 |

По числу поверхностей: **109** объектов с одной `Surface`, **6** с более чем одной
(`SpaceStation #5297` — 5; `SolidPipe_Rail #5713`, `PlantIsland #5745`, `SolidPipe #6423`,
`SolidPipe_Rail_blocker_Left #7563`, `SolidPipe_RailBlocker_Right #7622` — по 2),
**1** с нулём (`HugeGround11 #3416`, у него вместо `Surface` — `ShaderSurface`).

Для сравнения по всему проекту: 2032 материала (у 1995 `MATF=0`, у 1998 `MADA=0`), 2543
поверхности. Самые частые `MATV` (раскладка — `D3DMATERIAL9`, доказано экспортами
`GetMaterial() → _D3DMATERIAL9` и `SetNewMaterial(D3DMATERIAL9)` в DLL типа `Material`):
`(1,1,1,0 | 1,1,1,0 | 0,0,0,0 | 1,1,1,0 | 20)` ×427,
`(0,0,0,0 | 1,1,1,0 | 0,0,0,0 | 1,1,1,0 | 20)` ×297.

---

## 6. §7.4 Доступность MSAA

### 6.1 Что установлено

| Факт | Где | Подтверждение |
|---|---|---|
| Параметры создания поверхности/back buffer | `DirectGraphicsChannel` `+0xA4`, `ResetDevice` RVA `0x12D0` | `D3DPRESENT_PARAMETERS` заполняется целиком, см. §2.4 |
| `MultiSampleType` | там же | наибольший `i ∈ [0..15]` с `CheckDeviceMultiSampleType(format, windowed, i, NULL) >= 0` **и** `i < multiSampleCount`; иначе `0` (NONE) |
| `MultiSampleQuality` | там же | **не выставляется никогда** → 0 |
| Желаемое число сэмплов | `+0xAA8`, `SetMultiSampleCount` (RVA `0x12C0`) | одно присваивание; применяется только следующим `Reset` |
| Кто включает MSAA | `Command` опкод **29** | `dg->SetMultiSampleCount(value)` + `dg->ResetDevice()` |
| Кто переключает стейт | `Command` опкоды **13/14** | `SetRenderState(161 D3DRS_MULTISAMPLEANTIALIAS, 1/0)` |
| Откуда берётся значение | `SavedConstants::AntiAliasingSampleCount` | порт 0 у `Command COVA=29`; в `Support/Options.cgr` — 0.0 |
| Где инстансы | `Stage/XX_Camera.cgr #916` (On), `#918` (value), `#920` (Off); `Support/Options #3180/#3182/#3185`; `gui/XX_PauseScreen #1176/#1178/#1181`; `gui/XX_gui #10802/#10804/#10807`; `XX_StartHere #5609/#5610`; `Render_IndustrialTunnel #7473` (Off, **без родителей — мёртвый**) | `Command`-инстансы из графа |
| Достижимость в кадре | только `XX_Camera` (через `Do_GameplayCam`); остальные — из меню/опций | обход кадра от `#900` |
| `D3DPRASTERCAPS_MULTISAMPLE_TOGGLE` | не проверялось | нужен `GetDeviceCaps` в игре |
| MSAA на offscreen target'ах | **нет** | у всех 35 `RenderTexture` `RHDR=0`, `RHCS=0`, формата в графе нет, MSAA-параметров нет |

Итог: **в штатной конфигурации MSAA выключен** (`multiSampleCount = 0`), и включается он только
через опции/меню, ценой полного `Reset` устройства. Включение `D3DRS_MULTISAMPLEANTIALIAS` само
по себе на single-sample back buffer ничего не даёт — нужен multisampled target, а его даёт
только `MultiSampleType > 0` в present params.

### 6.2 Что это значит для «объектного MSAA»

| Вопрос §7.4 | Ответ |
|---|---|
| Есть ли штатная настройка MSAA | **есть** — `Command COVA=29` (через `Reset`) и `13/14` (стейт) |
| Кто владеет параметрами создания и `Reset` | `DirectGraphicsChannel`; из графа — `Command COVA=29` и `SetFullScreenDeviceMode` |
| Кто переписывает `MULTISAMPLEANTIALIAS` | только `Command` 13/14; `SetDeviceStates` состояние 161 **не трогает** (в списке 103 состояний его нет) |
| На single-sample target | настройка недоступна; чтобы она заработала, нужен `SetMultiSampleCount(2/4/…)` + `Reset`, то есть глобальная смена режима, а не объектная |
| Альтернатива | свой multisampled RT для объекта + resolve + композиция (см. §7.5), либо согласиться на «MSAA для всех» |

**Ключевое ограничение:** объектного MSAA в этой архитектуре нет и дешёвым способом не
появится — `MultiSampleType` принадлежит swap chain'у, а не объекту. Реалистичный контракт для
3D Tweaks: «MSAA для объекта» = либо переключатель `D3DRS_MULTISAMPLEANTIALIAS` на уже
multisampled target (работает только когда игра сама включила MSAA в опциях), либо отдельный
проход объекта в свой MSAA-RT с resolve. Первое надо явно показывать в UI как «доступно, если
игра запущена с MSAA», второе — отдельным этапом.

### 6.3 Что проверить в игре

1. `GetRenderTarget(0)` → `GetDesc()` → `MultiSampleType`/`MultiSampleQuality` back buffer'а при
   MSAA off и on в опциях. Это прямой ответ «какой target реально».
2. `GetDepthStencilSurface()` → `GetDesc()` — формат и MSAA глубины (ожидается `D24S8`/`D16`,
   тот же MSAA, что у цвета).
3. `GetDeviceCaps().RasterCaps & D3DPRASTERCAPS_MULTISAMPLE_TOGGLE` — разрешено ли переключать
   `MULTISAMPLEANTIALIAS` внутри сцены на этом драйвере.
4. Смена `PostProcessorID` в опциях (0 → 3) — появляется ли `#1811` и меняется ли MSAA.

---

## 7. §7.5 Шейдер и композиция

### 7.1 Конвейер игровых объектов — fixed-function

| Что | Значение | Подтверждение |
|---|---|---|
| Тип конвейера | **fixed-function** | ни один объектный канал не зовёт `SetVertexShader`/`SetPixelShader`; вся геометрия через FVF |
| Геометрия объектов | `Aco_DX8_ObjectDataChannel` и его наследники (`Tune_*`, `Primitive`, `CustomGeometry`, `HLSLObject`) | у корпуса машины — обычный `3D ObjectData`, **не** `Tune_Car` (см. §5.3) |
| Вершинный формат | **FVF**, не declaration | `ObjectData::StreamVertexData` → `dev->SetFVF(fvf)` (vt[89]), затем `SetStreamSource`/`SetIndices` |
| FVF и stride | вычисляются в `CreateVertexBuffer` (RVA `0x1BC0`) | `GetFVFlags` (vt[52]) / `GetVertexSize` (vt[53]); у `Tune_Forest` 0x14 (XYZ\|TEX1) или 0x18 (+DIFFUSE), см. render-журнал §2.2 |
| Материал | `IDirect3DDevice9::SetMaterial` (`D3DMATERIAL9`) + `SPECULARENABLE` + `TEXTUREFACTOR` | `Material::CallChannel` RVA `0x1D40`: `SetMaterial(&this->+0x7C)` (vt[49]), `SetRenderState(29, specular!=0)`, `SetRenderState(60 TEXTUREFACTOR, alpha<<24 \| diffuse)`; структура 68 байт — ровно `D3DMATERIAL9` |
| Блендинг/Z | на `Surface`, не на материале | `SUSB`/`SUDB`/`ZBUF`/`ZBWR`/`ZBI2`/`ALPR`/`ALRF` |
| Текстуры | texture-stage states + `D3DRS_WRAP0+i` + `ADDRESSU/V` | `Surface::DoDrawSurface` |
| Шейдерные константы | не используются | нет `SetVertexShaderConstant*` в объектном пути |
| Активные VS/PS в игровом объекте | **none** | следствие fixed-function |

То есть **входы пиксельного шейдера** для объекта — это: интерполированные `COLOR0`
(если `COLORVERTEX=1` и в FVF есть `D3DFVF_DIFFUSE`), `TEXCOORD0` (из `TEX1`), результат
`SetMaterial` (не для PS, а для FF), и `TEXTUREFACTOR` (стадия `D3DTA_TFACTOR`).
Регистров/сэмплеров «назначает» не игра, а FF-стадии: `COLOROP/ALPHAOP` с аргументами
`DIFFUSE`/`TEXTURE`/`TFACTOR`.

### 7.2 Программируемый конвейер всё-таки используется — но пост-эффектами

| Канал | Где | Что делает |
|---|---|---|
| `ShaderSurface` (тип `FB68CC7D`) | `RenderCommon #1011 'Membrane Surface'`, `#1079 'Radial Blur'`, `#1014/#1083 'DX8 PixelShaderSurface'`; `Render_IndustrialTunnel #199/#1699/#3667/#3830/#4815 'Radial Blur'`, `#4654 'Ocean Waves Shader'`; `XX_StartHere #690/#1829/#1844` | ассемблирует шейдер (`D3DXAssembleShader`), рисует свою геометрию |
| `HLSLObject` (тип `F31897FC`) | `Render_IndustrialTunnel` 16 инстансов (`#1719`, `#1774`, `#1781`, `#1790`, `#1798 'Effect'`, `#1807`, `#4532`, `#4551`, `#6816`, `#7063`, `#7084`, `#7929`, `#7976`, `#7998`, `#8004`, `#8019`), `XX_StartHere` 10 | `D3DXCreateEffect`/`D3DXCreateEffectCompiler`; полноценный effect-объект |
| `FastShaderStencilShadowObject` | `RenderCommon #1942/#1967/#2735`, `TuneThruster #238` | стенсил-тени на ассемблерном шейдере |
| `ShaderInfo` | рядом с каждым `ShaderSurface` | параметры шейдера |

Следствия:

- **Игра сама переставляет VS/PS внутри кадра** (Radial Blur, Bloom-цепочка, Outline, Painting,
  океан). Значит скрипт, поставивший свой PS «на весь кадр», будет сбит ближайшим
  `ShaderSurface`.
- **Океан (`HugeGround11`)** — единственный объект игровой сцены (не полноэкранный квад) на
  программируемом конвейере: `3D Object #3416 'HugeGround11'` (в `Render_IndustrialTunnel`,
  `#3413/#4313 Do_HugeGround`) → `ShaderSurface #4654 'Ocean Waves Shader'` →
  `CubeTexture #4655` (DDS-куб 98 426 Б) + `HLSLObject`. Это готовый **пример того, что движок
  умеет рисовать объект своим шейдером** — и лучший кандидат для проверки «подмена программы
  на объекте вообще возможна».

### 7.3 Можно ли поставить свой PS вокруг штатного draw

Разбор пути (см. §5.1) даёт точный ответ:

- В объектном пути **никто не зовёт** `SetPixelShader`/`SetVertexShader` — ни `3D Object`,
  ни `Surface`, ни `ObjectData`, ни `Material`, ни `Texture`. Значит PS, поставленный перед
  вызовом `StreamVertexData`, **доживёт до `DrawIndexedPrimitive`**.
- Но `SetFVF` (внутри `StreamVertexData`) при активном вершинном шейдере D3D9 трактует как
  «объявление из FVF». Это законно: FVF-компоненты отображаются в `POSITION0/NORMAL0/COLOR0/
  TEXCOORD0`, что для `vs_3_0` допустимо. То есть FVF-геометрия **совместима** с VS.
- `ps_3_0` требует `vs_3_0` (D3D9 не разрешает `ps_3_0` с fixed-function vertex pipeline).
  Значит «просто прицепить ps_3_0» нельзя: нужен свой VS, который воспроизведёт
  `world*view*proj` из `SetTransform` (игра ставит `WORLD` на объект, камеру — через
  `dg->SetProjectionMatrix` и `D3DTS_VIEW`). Для `ps_2_0` такого ограничения нет — это
  естественная цель первого шага.
- **Проходы, где материал несовместим с подменой**: прозрачные панели Boomer (`SUSB/SUDB`
  задают аддитивную модуляцию), `Tune_Thruster` с `ZBI2=-0.0`, любые поверхности с
  `COLORVERTEX=1` + `DIFFUSE` в FVF (PS получит цвет в `COLOR0`, но FF-модуляция текстуры
  делается стадией, а не PS). Для них нужен либо PS, читающий `COLOR0`, либо отказ.

### 7.4 Изоляция пикселей объекта и композиция

Готовые механизмы в игре, на которые можно опереться:

| Механизм | Кто | Что даёт |
|---|---|---|
| Копия back buffer в текстуру | `Command` опкоды 33/34 (`Copy back buffer to texture [streched]`) | RT-текстура с уже нарисованной сценой; но в ней **все** объекты, не только нужный |
| Свой RT на время детей | `RenderTexture::RenderInTexture` (RVA `0x2510`) | готовый шаблон «поставить target → дети → восстановить RT+depth+viewport» |
| «Чёрный»/«белый» проход сцены | `Do_RenderBloomPass`, `Do_GlowyCliff`, `Do_RenderPlayerCarBlack` | пример изоляции по материалу: игра уже рисует подмножество сцены отдельным проходом |
| Изолированные поверхности | `SmartSurface`/`SmartSurfaceUnique` (`DrawSmartSurface`, `Surface #537`) | игра умеет рисовать «умные» поверхности отдельно |

Что известно про порядок и ограничения:

- В штатном режиме (`PostProcessorID = 0`) back buffer — единственный target; пост-эффекты
  читают его копию. Значит **свой RT для объекта технически встаёт** в любую точку, где
  target можно переключить и вернуть, — то есть внутрь `RenderInTexture`-подобной обёртки.
- **Opaque/transparent разделены**: `3D Object` сначала зовёт все `DrawSurface`, потом все
  `DrawTransparentSurface`. Для изоляции «только opaque» или «только transparent» точка есть
  (`Surface::DrawSurface` vs `DrawTransparentSurface`).
- `RHCS=0` у всех RT — игра **не очищает** свои render target'ы. Свой RT надо чистить самому.
- `StretchRect` ограничен форматами/`D3DPOOL_DEFAULT` (см. MS-документацию); формат RT в графе
  не задан, реальный формат создаётся в `RenderInTexture` через `D3DXCreateTexture`/`CreateTexture`.
- Resolve MSAA в игре не используется (нет multisampled RT), поэтому «как игра делает resolve»
  подсмотреть негде — только стандартная схема `StretchRect` с multisampled поверхности.

**Про «повторный вызов канала с побочными эффектами»**: `RenderInTexture` при `RTBS=1` может
пересоздать текстуру, а `Command` 33/34 — скопировать кадр. Повторный вызов канала объекта
(`CallChannel`) сам по себе безопасен по состоянию (он только ставит стейты и рисует), но
**удвоит** вершины/частицы в буферах, если канал их обновляет в `CallChannel`
(так делают `Tune_Forest`/`Tune_Wall` при `UpdateThisFrame?`). Поэтому изоляция через
«вызвать канал ещё раз» — плохой путь; правильный — обёртка существующего вызова.

### 7.5 Бюджет

Замеров в игре нет. Что уже известно из статики: пост-эффекты используют `ps_3_0`
(`HLSLObject`/`ShaderSurface` с `D3DXCreateEffect`), значит SM3 существует на целевой машине
(подтверждено и `skybox-procedural.md`: vs/ps 3.0, 4 одновременных RT, `A8R8G8B8`/`A16B16G16R16F`/
`A2B10G10R10` как render target). Цифры CPU/GPU-стоимости — только замером (§9).

---

## 8. Как это воспроизвести

### 8.1 Граф

```powershell
cd Tools\CgrPy
$env:AUDIOSURF_DIR="C:\Users\Unchp\source\repos\Audiosurf-Tweaker\Audiosurf_Steam"
.\cgrpy.cmd query find ".*" --type "Present"          # 7 инстансов + 5 заглушек
.\cgrpy.cmd query find "Begin|End Scene"              # Command-инстансы
.\cgrpy.cmd query dec XX_StartHere 900 --depth 2       # верх кадра (13 детей)
.\cgrpy.cmd query dec Render_IndustrialTunnel 905      # 49 шагов RenderNormal
.\cgrpy.cmd query dec Render_IndustrialTunnel 7357     # 21 шаг RenderMinimalist
.\cgrpy.cmd render find Render_IndustrialTunnel Do_RenderRoad
.\cgrpy.cmd query parents Render_IndustrialTunnel 3793 # кто питает RT
```

Готовые скрипты сессии — `Temp/RE/*.py` (`links.py`, `walk.py`, `commands.py`, `rt.py`,
`typecount.py`, `frame_dump.py`, `disrange.py`, `scan_d3d.py`, `scan_scene2.py`).

### 8.2 Бинарники (IDA)

| Что смотреть | Модуль | Как |
|---|---|---|
| `CreateD3D`, `ResetDevice`, `SetDeviceStates`, `SetRenderState` | `E2D1C95B` | `decompile <rva>`, база уже есть (`*.i64` рядом) |
| опкодная таблица `Command` | `A550BB21` `0x1DE0`, таблица `0x2ED0` | `decompile 0x1de0`, таблица — чтение dword'ов |
| `DrawSurfaces`/`DrawTransparentSurfaces` | `10C20C0A` `0x14C0`/`0x1610` | |
| `DoDrawSurface`/`DrawSurface`/`DrawTransparentSurface` | `3237CF29` `0x1BC0`/`0x1810`/`0x2070` | |
| `StreamVertexData` | `21A8923D` `0x3920` | |
| `RenderInTexture` | `89E051CA` `0x2510` | |
| `PresentChannel::CallChannel` | `5A4A4C8D` `0x1420` | |
| vtable'ы всех типов | любой | `cgrpy vtdump <dll>` / `--type "<имя>"` |

Проверка «кто на самом деле зовёт слот» — не байтовым сканом, а `decompile` + таблицами
переходов: у `DirectGraphics` и у `IDirect3DDevice9` слоты совпадают по смещениям, поэтому
`+0xA8` в чужом модуле почти всегда `SetViewPort`, а не `EndScene`.

---

## 9. Открытые вопросы и что мерить в игре

> Часть вопросов имеет статический ответ после [перепроверки](#10-перепроверка-границы-hud-и-объектной-отрисовки).
> Текущие проверки в игре собраны в [§7 плана](lua-directx-api.md#7-результаты-re-quest3d-и-оставшиеся-проверки).

### 9.1 Блокирует контракт §3 (граница кадра)

1. **Сколько `EndScene` на показанный кадр на самом деле.** Замер: в `hk_end_scene` считать
   вызовы на один `Present`-канал и логировать пару (счётчик, номер графового кадра из
   `EngineInterface::GetTreeCalculateCount`). Это окончательно решает спор «один или несколько»
   и определяет, можно ли опираться на `EndScene` как на кадровую границу (сейчас — нет,
   опираемся на `Present`).
2. **Точка «между миром и HUD»**: подтвердить, что `XX_gui::Do_GUI` действительно первый
   элемент UI в геймплее и что при `PostProcessorID > 0` он уже на back buffer'е. Замер:
   обёртка `channel_shim` на `Do_GUI` + `is_rendering_to_back_buffer` + дамп `GetViewport`.
3. **`Do_ScreenEffect` (#6162)** при `PostProcessorID ≥ 3` перезаписывает кадр после HUD —
   проверить, что он не затирает пользовательский draw (по коду он копирует back buffer в RT
   и рисует полноэкранный квад, то есть **затрёт**).

### 9.2 Блокирует §7.2

4. Совпадение указателей: `g_bound_device` vs `*(void**)(dg+0x80)` в геймплее, в меню, после
   alt-tab, после смены разрешения и после переключения fullscreen (`SetFullScreenDeviceMode`
   пересоздаёт устройство).
5. Работает ли `GetUniqueChannel` до первого графического канала (ожидание: `nullptr` +
   debug-сообщение).
6. Воспроизводится ли failed `Reset` и что при этом с указателем (по коду — `nullptr` до
   следующего `CheckDeviceRestore`).

### 9.3 Блокирует §7.3

7. **Правило `GetChannel(name)` при дубликатах.** От него зависит, какой из трёх
   `Do_RenderPlayer` и из девяти `Do` в `RenderCommon` реально исполняется. Надо прочитать
   `A3d_ChannelGroup::GetChannel(const char*)` в `HighPoly` (по журналу — RVA `0x95D0`-область)
   и подтвердить, что берётся первый по индексу.
8. Подтвердить в игре, что `#7477` (дорога) исполняется один раз на кадр и что
   `DrawTransparentSurfaces` вызывается (у `#7485` `SUTR=1`, значит да).
9. Счётчик `DrawIndexedPrimitive` на кадр (для цены объектных хуков) и распределение по
   поверхностям на машине (ожидается ~291 поверхность в ветке одного персонажа).
10. Сколько раз в кадре вызывается один и тот же `3D Object` (отражение машины — второй раз).
11. Семантика параметров `Surface`, которые в коде не подтверждены поимённо:
    `ALPL=1` у всех 2543 поверхностей (влияет ли это на освещение — от него зависит, нужен ли
    PS, читающий `COLOR0`), `SURS` (32 байта) и `SUTI` (32 байта) — сеттеров с такими именами
    в экспортах нет; `ALRF=8` при `ALPR=0` у всех (мёртвое поле или нет).
12. `OBUC` у `3D Object` (1 байт, значение 1 у 14 объектов проекта) и `CHTM=01` у 16
    case-ветвей `PlayerCar.cgr` — неизвестные флаги, могут менять поведение отрисовки.
13. **Слот 67 у геометрии** в `Surface::DoDrawSurface` (RVA `0x10001F17`): вызывается с
    `D3DXMATRIX` по значению, но ни `3D ObjectData` (0–63), ни `Tune_Wall` по дампу vtable
    до него не дотягиваются. Либо таблица длиннее, чем показывает `vtdump` (у `Tune_Forest`
    в render-журнале видели 80 слотов), либо это метод другого семейства. Нужен точный дамп
    `??_7Aco_Tune_Wall@@6B@` в IDA, а не эвристика `vtdump`.

### 9.4 Блокирует §7.4

14. `MultiSampleType`/`Quality` фактического back buffer'а и depth при MSAA off/on
    (`GetRenderTarget(0)->GetDesc()`, `GetDepthStencilSurface()->GetDesc()`).
15. `D3DPRASTERCAPS_MULTISAMPLE_TOGGLE` на целевом драйвере.
16. Что делает `SavedConstants::AntiAliasingSampleCount` при значении > 1 (доступно ли оно в
    UI опций и переживает ли `Reset`).

### 9.5 Блокирует §7.5

17. Что реально создаёт `RenderInTexture`: формат `D3DXCreateTexture`/`CreateTexture` для
    `RenderTexture` (в графе формата нет) и совместим ли он с `StretchRect` из back buffer'а.
18. Проходит ли `ps_2_0` на объекте: поставить PS в обёртке `StreamVertexData` и сравнить
    кадр (это и есть «диагностический draw» этапа 2 плана).
19. Совместимость `SetFVF` + `vs_3_0` на этом драйвере (в теории законно, на практике надо
    увидеть картинку).
20. Стоимость: CPU-компиляция HLSL, GPU-проход на объекте, resolve своего MSAA-RT.

### 9.6 Ограничения самого отчёта

- Всё, кроме §3.1 (порядок кадра по графу) и §5.2/5.3 (индексы объектов), получено **чтением
  кода и графа**, а не наблюдением в игре. Динамических трасс не снималось.
- Формат `RenderTexture` в графе не задан; реальные `D3DFORMAT` — только замером.
- Ничего в `Audiosurf_Steam/` не менялось; новые базы IDA (`10C20C0A`, `3237CF29`, `21A8923D`,
  `376A9C13`, `A550BB21`, `89E051CA`, `AB37DFCA`, `2B10BAE4`) созданы рядом с DLL и сохранены
  вместе с аннотациями; существующие базы (`HighPoly`, `E2D1C95B`, `5A4A4C8D`, `BC052C38`,
  `6514FE12` и др.) открывались и сохранялись, не пересоздавались.

## 10. Перепроверка границы HUD и объектной отрисовки

7 декабря 2026 г. Граф проверен запросами CgrPy и повторным разбором
выбранных CGR через `cgr.project.Group` из исследовательской копии.
Машинный код проверен в существующих базах IDA и через CgrPy.
Выводы ниже статические. Адреса инструкций приведены как RVA,
если явно не указана база `0x10000000`.

### 10.1 Мир и HUD

| Проверка | Результат |
|---|---|
| `query switch XX_StartHere 856` и `query dec XX_StartHere 24 --depth 2` | `#856` выбирает по `StartupState`. Ветка 5 вызывает `#1624 Do_MainGameMode → #24 Do_Gameplay`. В порту 0 у `#24` подряд идут позиция 5 `#45 Do_RenderGameWorld`, позиция 6 `#3569 If` для `Hinter::Do`, позиция 7 `#2 Do_GUI`. Результаты находятся в отдельной ветке 6. |
| `query dec XX_StartHere 45 --depth 4`, `query parents XX_StartHere 2`, `query dec XX_StartHere 2 --depth 3` | `#45 → #1809 DoRender` включает динамические текстуры, `Render_IndustrialTunnel::Do`, затем `#45` вызывает `RenderCommon::Do`. В `Render_IndustrialTunnel #7358` выбирается Normal или Minimalist. У `#2` единственный локальный родитель `#24`. Дети `#2` по очереди вызывают `XX_gui::Do_GUI`, `XX_PauseScreen::Do` и `AlertWindow::Do`. Привязка по `XX_StartHere #2` обходит неоднозначное внутреннее имя `Do_GUI` в группе `XX_gui` (#0 и #384). |
| `disasm --type ChannelCaller 0x10e0 --count 70`, сырой `CHIC` из CGR | В DLL `9E2350D9` на `0x10E3` вызывается `CheckRenderCount`. На `0x1117` вызывается слот 1 каждого ребёнка порта 0 по порядку. В распакованном `XX_StartHere.cgr` у `#2` `CHIC=00` по смещению чанка `0x6F9`. Это подтверждает мемоизацию тела канала в графе. Вход шима до `CheckRenderCount` следует считать отдельно, если игра вызовет этот экземпляр повторно. |
| `query dec Render_IndustrialTunnel 7050 --depth 5`, `query parents Render_IndustrialTunnel 7050` | `Render_IndustrialTunnel #7050 Do_ScreenEffect` стоит у `#1 Do` на позиции 4 после ветки детализации. Для `PostProcessorID=3/4` здесь выполняются Outline/Painting, RT в этой же группе — `#7059` и `#1771`. Эта ветка и её зеркала в freeride выполняются **до** `XX_StartHere #2`. `XX_StartHere #7050` проверяет название и автора песни. |
| `query dec XX_StartHere 6162 --depth 4`, `query dec XX_StartHere 6199 --depth 5`, `query dec XX_StartHere 6171 --depth 5` | После HUD, в конце `#24`, `#6162` при `ShadermodelAtInit >= 3` доходит до `#6167`. У переключателя три ветки: 0 пустая, 1 Color Correction, 2 Negative. Ветви 1/2 копируют уже собранный back buffer и рисуют эффект на его основе. Следовательно, скриптовая графика может пройти через ту же обработку, что мир и HUD. Фактический результат проверяется маркером в кадре. |
| `query parents XX_StartHere 1806`, `query dec XX_StartHere 1806 --depth 3`, `query dec XX_StartHere 45 --depth 4` | Ветвь `#1806 → #1800 → #1902 → #1811` существует, но у `#1806` нет локального родителя, а фактический `#45 → #1809` её не содержит. Наличие `PostProcessorID>0` не доказывает промежуточный RT `#1811` в штатном кадре. |

У `XX_StartHere #57` опкод 0, у `#65` опкод 1. В IDA у
`Command::CallChannel` (`A550BB21`, `0x1DE0`) элементы таблицы
`0x2ED0` и `0x2ED4` ведут в `0x1E44` и `0x2EB5`.
Первый вызывает COM `BeginScene` на `0x1E52` и идёт в эпилог
без проверки `HRESULT`. Второй сразу идёт в эпилог. В графе AA может
переустанавливаться между `#69 Do_BeginScene` и `#2`, например через
`#5611 → XX_Camera::Do_ApplyChosenAA`. При ненулевой настройке и
`State_Gameplay` эта ветка включает `Multi sample type (value)`.
Для первого игрового кадра нужен след успешного `BeginScene`,
возможного Reset и фактического draw. Число реальных D3D `EndScene`
за представленный кадр остаётся предметом замера.

Итог для API. `before` на `XX_StartHere #2` подходит по порядку
штатного игрового графа. В живой игре остаётся подтвердить target,
viewport, открытое состояние сцены и видимость маркера в режимах 0,
1/2 и 3/4. Это уточняет §3.5–3.6 и §9.1, в том числе привязку
`#7050` и назначение `#1811`.

### 10.2 Объект, поверхность и геометрия

| Метод или вызов | Проверенные инструкции и получатель |
|---|---|
| `3D Object::CallChannel` | DLL `10C20C0A`, vtable `0x4150`, слот 1 → `0x12B0`. У первого цикла `GetChild` на `0x139A`, сравнение base GUID `Surface`, затем `SetWorldMatrix` дочерней поверхности и `call [edx+0x4C]` на `0x13E8` (слот 19). У второго цикла `GetChild` на `0x1413` и `call [edx+0x54]` на `0x1461` (слот 21). Получатель обоих draw-вызовов — дочерний `Surface`. |
| `3D Object::DrawSurfaces` и `DrawTransparentSurfaces` | В той же vtable слоты 17/18 действительно ведут в `0x14C0` и `0x1610`. Их собственные вызовы методов дочерних поверхностей находятся на `0x15EE` и `0x173E`. У штатного `CallChannel` свои отдельные петли. Хук только слотов 17/18 не перехватит этот путь. Вызов `[eax+0x44]` на `0x130C` относится к порту видимости (числовому ребёнку). |
| `Surface::DoDrawSurface` | DLL `3237CF29`, слот 20 → `0x1BC0`. Ставит `ADDRESSU/V` на `0x1DC4/0x1DD9`, вызывает текстуру на `0x1DE5`, затем материал. На `0x1EA7` получает геометрию через `GetChild(0)`, на `0x1F17` передаёт ей 64 байта матрицы в слот 67 и на `0x1F2C` вызывает слот 1, если разрешён штатный draw. |
| Слот 67 `ObjectData` и `Tune_Wall` | Полный дамп `cgr.pe.Image.vtable(rva, 90)` у `21A8923D` (vtable `0x7178`) даёт `[67] → 0x31C0 SetWorldMatrix(D3DXMATRIX)`. IDA подтверждает копирование 16 DWORD и `ret 0x40`. У `TuneWall.dll` vtable `0x7748`, слот 67 ведёт в thunk `0x5B4A` с импортом того же метода. Прежняя граница в 64 слота — лимит CLI `vtdump`. |
| Слот 22 `StreamVertexData` | У `ObjectData` слот 22 ведёт в `0x3920`. Его `CallChannel` вызывает этот слот через `+0x58` на `0x1987`. У `Tune_Wall` `CallChannel` (`0x3120`) вызывает этот же слот на `0x3230` или `0x3259` в зависимости от ветки. Слот 22 у `Tune_Wall` ведёт в импортный thunk `0x5C52` на `ObjectData::StreamVertexData`. Проверки кандидата на поздний override должны учитывать, что внутри ещё устанавливаются FVF/стримы/индексы. |

Разрешение CGR-связей сверено отдельно. В `Render_IndustrialTunnel`
родитель `#7477 ZZRoadSurfaceWhite` — `#158 Lvl7_ExtruderRoadSurface`.
У `#7477` в порту 2 стоит `Surface #7485` с `SUTR=1`. Её порт
0 ведёт к `ChannelSwitch #2073`, чьи ветки — `Tune_Wall #2071/#2132/#181`.
`HighPoly!A3d_Channel::GetChild` (`0xB710`) разрешает каналы-посредники
через их слот 8. У `ChannelSwitch` (DLL `B6225961`) слот 8,
`GetChannelFromChannel` (`0x1230`), возвращает выбранного ребёнка
после сравнения GUID. Поэтому слот 67 на этом пути получают экземпляры
`Tune_Wall`. У `Actors/PlayerCar_Rocket2 #1 Rocket2_StaticFront`
в порту 2 стоят поверхности `#15/#8/#47`. У `#15` геометрия
`ObjectData #16` и текстура `#391 RocketLightingMap.tga`.

Правило дубликатов подтверждено в IDA. `HighPoly!A3d_ChannelGroup::GetChannel(const char*)`
начинается на `0x8E20`. На `0x8E49` перебирает элементы по слотам
с нуля и на `0x8E5F` делает `stricmp`, возвращая первое совпадение
по порядку внутреннего списка. Для Lua-хендла на конкретный объект
предпочтителен явный индекс при дублях.

Для `on_draw` использовать штатный слот 1 объекта. Слот 22 — поздний
кандидат для нужных override, если они теряются после входа в слот 1.
Подтверждённое тело `Surface` задаёт адресацию сэмплеров, а путь
содержит виртуальные вызовы материала, текстуры и геометрии. Поэтому
сохранение `MINFILTER/MAGFILTER/MAXANISOTROPY` и MSAA от входа до
фактического draw является критерием живой трассы. Для сверки дампов
использованы `vtdump --type '3D Object'`, `vtdump --type Surface`,
`disasm --type ChannelSwitch 0x1230`, `disasm --type Tune_Wall 0x3120`
и точечные чтения thunk-ов `0x5B4A/0x5C52`.

## 11. Контрольная сцена для Lua Direct3D API 10

Проверено 2026-12-18 через CgrPy и IDA Pro 9.3 MCP на исследовательской
копии. У `XX_StartHere`, `Render_IndustrialTunnel`, `RenderCommon`,
`PlayerCar`, `PlayerCar_Sword2` и `PlayerCar_Rocket2` SHA-256 совпали
с живой Steam-установкой. IDA открывала временные копии существующих
баз. SHA-256 исходных `.i64` после закрытия совпали с исходными.
Результаты игровых прогонов записаны в §11.4 и §11.5. Состояние по фазам
и порядок снятия trace описаны в [плане API 10](lua-directx-api-10.md).

### 11.1. Объекты и материалы контрольной сцены

Pointman Elite в меню ссылается из `VehicleSelector_RenderVehicle #341`
на `PlayerCar_Sword2::Do_Render`. В геймплее тот же экспорт достигается
из `PlayerCar #3`, ветка 8 через импорт `#93`. `PlayerCar_Sword2 #357`
вызывает `#356 → #225`, где идут объекты `#281` и `#218`, затем
турбины. `#218` — основной контроль. Десять объектов группы носят
имя `sword2`, для подписки нужен индекс.

| Объект | Surface | ObjectData / материал | Текстурный ребёнок на stage 0 | Вершины / треугольники |
|---|---|---|---|---:|
| Sword2 `#218` | `#233 MainDeck` | `#234 / #235` | `#328 PointmanProLightingMap.tga` | 199 / 178 |
| Sword2 `#218` | `#249 FlareFins` | `#250 / #251` | `#328 PointmanProLightingMap.tga` | 233 / 152 |
| Sword2 `#218` | `#265 Canopy` | `#266 / #267` | `#328 PointmanProLightingMap.tga` | 78 / 68 |
| Rocket2 `#1` | `#15 Cockpit` | `#16 / #17` | `#391 RocketLightingMap.tga` | 749 / 500 |
| Rocket2 `#1` | `#8 CanopyFlatColorPart` | `#32 / #33` | — | 605 / 370 |
| Rocket2 `#1` | `#47 Cockpit` | `#48 / #49` | `#391 RocketLightingMap.tga` | 180 / 152 |

У всех шести поверхностей сохранены `SUTR=0`, `SUSB=SUDB=0`,
`ZBUF=0`, `ZBWR=1`, `ZBI2=0`, `ALPR=0`. У всех шести
мешей `VRFL=0x312`, есть `VPPI/VNNI/VTD0–2`, нет массива
вершинных цветов, `POTY=4`. По пересборке FVF в ObjectData ожидаются
`XYZ | NORMAL | TEX3` и stride 48. В фазе 0 сравнить предсказание
с фактическими `SetFVF`, stride и параметрами indexed draw по таблице.
Отсутствие `DIFFUSE` в FVF означает отсутствие входного массива
вершинных цветов. Цвет, вычисленный штатной вершинной стадией для
пиксельного шейдера, проверяется отдельно.

У Sword2 `MainDeck` — контроль с белым emissive и текстурой.
`FlareFins` и `Canopy` получают emissive из вектора
`XX_StartHere #5632 Color_RingGlobal_wInertia` с добавками 0,41 и
0,33 соответственно. У обеих поверхностей Rocket2 с текстурой и у
плоской детали тот же источник с разными добавками. В сохранённом
`MATV` у всех шести `Diffuse.a=0`. Для первого шейдера на этих
opaque-поверхностях задать выходную альфу явно. До игрового сравнения
значение выходного `COLOR0.a` и вклад текстурных стадий остаются
непроверенными.

Эти запросы CgrPy воспроизводят цепочки объектов и их родителей.

```text
query dec VehicleSelector_RenderVehicle 341 --depth 5
query switch PlayerCar 3
query dec PlayerCar_Sword2 Do_Render --depth 8
query parents PlayerCar_Sword2 218
render chain PlayerCar_Sword2 218
render chain PlayerCar_Rocket2 1
render callers PlayerCar_Rocket2 1
```

Для чисел использовался тот же кеш CgrPy, `cgr.cache.load_project()`.
У объектов взять `group.ports(object)[2]`. Для каждой дочерней
поверхности прочитать `channel.tag("SUTR")`, `ZBUF`, `ZBWR`, `SUSB`,
`SUDB`, `ZBI2`, `ALPR` и разрешить порты 0, 1, 2. `Mesh.from_channel`
из `cgr.mesh` даёт `fvf`, `vertex_count`, `triangle_count` и массивы
данных. `MATV` читался как `struct.unpack("<17f", matv)`. Штатный
launcher не запустил локальную venv, запросы выполнены тем же
`Tools/CgrPy/launcher.py` через установленный Python 3.13 с
`AUDIOSURF_DIR`, направленным на исследовательскую копию. Проверка
свежести кеша не сообщила расхождений.

### 11.2. Что видно в трёх точках нативного пути

| Граница | Проверка в IDA. База образов `0x10000000`, адреса в таблице — RVA |
|---|---|
| Выбор прохода Surface | `10C20C0A 0x12B0` вызывает дочерний слот 19 на `0x13E8` и слот 21 на `0x1461`. В `3237CF29 0x1810` opaque-ветка ставит состояние 27 в 0 на `0x1839`, затем вызывает тело поверхности. Transparent-ветка `0x2070` включает blending на `0x209D` и ставит пару факторов на `0x20B1/0x20C5`. |
| Установка состояния поверхности | `3237CF29 0x1BC0` выставляет Z-тест и Z-запись через Quest3D на `0x1C70/0x1C7E` и `0x1C9B/0x1CA9`. Вызывает установку текстуры на `0x1DE5`, материал на `0x1E92/0x1E9A` и геометрию на `0x1F2C`. При нуле текстурных детей ставит `SELECTARG1` с `DIFFUSE` и выключает следующую стадию на `0x1E33/0x1E44/0x1E55`. Наличие привязки `s0` само по себе не доказывает, что штатная стадия использует текстуру. |
| Реальная настройка геометрии и draw | В `21A8923D 0x3920` после проверок видимости выставляются FVF на `0x3B4B`, stream 0 на `0x3B66` и индексы на `0x3B76`. Индексированный triangle list идёт через `0x3C18`. На входе в `StreamVertexData` ещё может быть прежний FVF. При отсечении draw вообще не вызывается. `CreateVertexBuffer 0x1BC0` вычисляет FVF и stride по присутствующим массивам. |

Адреса вызовов для этой фазы сверены в Hex-Rays по существующим
базам трёх DLL. Материал и текстурные стадии уже выставлены у входа
в stream. Геометрия подтверждается непосредственно перед графической
операцией.

### 11.3. Фазы кадра и контроль перекрытия

- **Основной мир и HUD.** `XX_StartHere #24` вызывает `#45`, затем
  `#3569 Do_Hinter` и `#2 Do_GUI`. Внутри `#45` путь
  `#1809 → Render_IndustrialTunnel::Do` и последующий вызов
  `RenderCommon::Do` видны отдельно. В Normal основная машина идёт
  через `Render_IndustrialTunnel #519 → RenderCommon #1 → #273 →
  #5675 → PlayerCar::Do_Render`. В Minimalist через `#7360`
  вызывается тот же импорт `#519`. `XX_StartHere #6162` применяется
  после HUD при `PostProcessorID 1/2`. Outline/Painting
  `Render_IndustrialTunnel #7050` идут до HUD при ID 3/4.
  `XX_StartHere #1806` не является родителем фактического `#1809`,
  поэтому его offscreen RT `#1811` не следует считать целью этого кадра.
- **Отражение и radial.** `Render_IndustrialTunnel #6949 →
  PlayerCar #202 → #95 → PlayerCar_Sword2 #368` доходит до
  того же `#356 → #225 → #218` с изменённой матрицей объекта.
  Radial `#3907` через `#3895` вызывает
  `PlayerCar::Do_RenderForRadialBlur → PlayerCar_Sword2 #365`.
  Соответствующие ветви Rocket2 входят через `#457` и `#454`.
  Bloom `#1600 → #1636` вызывает `Do_RenderPlayerCarBlack`.
  Фактические вызовы контрольного корпуса в этом пре-пассе
  определяются по trace.
- **Depth перед HUD.** Даже при `PostProcessorID=0` штатный bloom
  в Normal может выполниться по условиям Shader Model и Detail.
  После основной машины `#2142 → #1934` вызывает
  `Command #5229` перед bloom-композицией.
  Вложенный `#1655 → #1855 → #1659` вызывает также `Command #1695`
  после неё. У обеих команд `COVA=12` — очистка только Z (§3.2).
  После очистки указатель на depth может остаться прежним. Для
  композиции с глубиной в этой ветке нужна проверенная точка до
  `#5229` либо другой источник окклюзии. Само расположение pre-HUD
  подтверждает порядок слоёв, а не сохранность Z.
- **Объекты перекрытия.** Для раннего контроля — обычный блок
  трафика перед кораблём в Normal без billboard traffic.
  Путь `#6434 → RenderCommon #3 → #4 → #5194 → #4325`
  доходит до `#4339 BlockCarrierTruck_11`, у его поверхности
  `#4342` сохранены `SUTR=0`, `ZBUF=0`, `ZBWR=1`.
  Проверяем перекрытие при совпадении экранных областей. Эти байты
  запрашивают локально включённые Z-тест и Z-запись (§11.4). Фактическое
  участие в depth проверяется в игре.
  После корабля `#1920` рисует в том числе тайлы. Штатный
  `RenderCommon #2 → #5975` ставит `TransparentTiles?=1`,
  поэтому обычные поздние тайлы служат для наблюдения порядка,
  а контроль непрозрачного позднего перекрытия ещё нужно подтвердить.
  `#2604 puzzleblock_noTransparency` существует, но его присутствие
  в CGR само по себе не доказывает, что эта ветвь рисуется в
  контрольном заезде.

Эти запросы CgrPy воспроизводят порядок ветвей.

```text
query dec XX_StartHere 24 --depth 2
query dec XX_StartHere 45 --depth 4
query dec XX_StartHere 2 --depth 3
query dec XX_StartHere 6162 --depth 4
query parents XX_StartHere 1806
query dec Render_IndustrialTunnel 7358 --depth 4
query dec Render_IndustrialTunnel 6949 --depth 4
query dec Render_IndustrialTunnel 3907 --depth 5
query dec Render_IndustrialTunnel 1636 --depth 4
query dec Render_IndustrialTunnel 1934 --depth 3
query dec Render_IndustrialTunnel 1659 --depth 2
query dec Render_IndustrialTunnel 7050 --depth 3
query dec Render_IndustrialTunnel 1920 --depth 3
query dec PlayerCar_Sword2 365 --depth 3
query dec PlayerCar_Sword2 368 --depth 3
query dec RenderCommon 5194 --depth 5
query dec RenderCommon Do_RenderBlockCarrierTraffic --depth 7
query dec RenderCommon 5975 --depth 5
```

### 11.4. Первый игровой trace и декодирование Z-стейтов

Lua-трасса из Steam-установки прочитана 2026-12-18.
`ScriptData/dx_api10_phase0/scene-trace.json` содержит три кадра
по 38 событий. `Logs/scripts-2026-12-18_21-03-13.log` фиксирует
запись JSON на engine frame `28735`. В каждом кадре порядок одинаков.

| Точка выборки | Blend | Src/Dst | Blend op | Z / Z-write | Z-func | Alpha test |
|---|---:|---|---:|---|---:|---:|
| Sword2 radial, первый stream | 0 | 2 / 4 | 1 | 1 / 1 | 4 | 0 |
| Sword2 отражение, первый stream | 0 | 5 / 6 | 1 | 1 / 1 | 4 | 0 |
| Sword2 основной мир, первый stream | 0 | 5 / 6 | 1 | 1 / 1 | 4 | 0 |
| pre-HUD | 1 | 2 / 4 | 1 | 1 / 1 | 4 | 0 |

Все выборки имеют viewport `2560×1369`. В отражении по сравнению
с основным миром менялся перенос WORLD по Y примерно на два юнита,
а компоненты переноса VIEW в этом кадре совпадали. Вызов корпуса
в нужной ветке подтверждается вложенными событиями вокруг того же
`#218`. Проверки viewport и одних только компонент VIEW для этой
задачи недостаточно. В каждом кадре после основного корпуса видны
оба вызова команд очистки Z `#5229` и `#1695` внутри поздней
bloom-композиции. `pre-HUD` отмечается между входом `#2`
и выходом из него, а `#6162` вызывается уже после выхода из `#2`.

Расхождение между `ZBUF=0` в CGR и `z=1` в Lua привело к
проверке сериализации `Surface` в `3237CF29`. Здесь адреса — RVA
от базы `0x10000000`.

| Этап | Адрес и результат |
|---|---|
| Чтение CGR | `LoadChannel 0x2400` читает байт `ZBUF` на `0x253C` и на `0x2547` пишет `!ZBUF` в `this+0x87`. На `0x2563` копирует байт `ZBWR` в `this+0x86`. |
| Запись CGR | `SaveChannel 0x2120` на `0x2258–0x226D` пишет `ZBUF` как инверсию `this+0x87`. На `0x227A–0x228D` пишет `ZBWR` из `this+0x86`. |
| Аксессоры | Слот 45 указывает на `GetCheckDepthBuffer 0x3150`, локальный возврат из `this+0x86` на `0x316A`. Слот 43 указывает на `GetWriteDepthBuffer 0x31D0`, локальный возврат из `this+0x87` на `0x31EA`. Если `GetResourceSurfaceChannel 0x3AE0` вернул связанную поверхность, аксессор делегирует ей. |
| Применение | `DoDrawSurface` ставит `D3DRS_ZENABLE` из слота 45 и `D3DRS_ZWRITEENABLE` из слота 43. Поэтому для локального материала `ZENABLE = ZBWR`, `ZWRITEENABLE = !ZBUF`. |

Это статически объясняет наблюдаемое `z=1, zwrite=1`. При штатной
отрисовке непрозрачной поверхности `SRCBLEND/DSTBLEND` могут уже
содержать нужные факторы, даже когда `ALPHABLENDENABLE=0`.
Первую пробу стекла имеет смысл начинать с сохранения
`ZENABLE/ZFUNC` и временного изменения записи Z и blend states.

В логе отсутствуют записи нативной пробы. DLL по пути загруженного
модуля отличается от диагностической по SHA-256 и не содержит
строки `dx10 scene trace`. До повторного прогона Lua-показания
относятся к первому входу в `StreamVertexData`, а FVF, stride,
привязки, фактическое число draw и состояние у этих draw остаются
гипотезой таблицы §11.1.

### 11.5. Повторный прогон с нативной диагностикой

Лог `scripts-2026-12-18_21-14-22.log` и актуальный
`ScriptData/dx_api10_phase0/scene-trace.json` прочитаны из Steam-установки.
У установленной DLL SHA-256
`AF2242098719AFA2F290A84A4A13BAC591EB94B29C07BCDA152A7A98D413F704`.
У JSON SHA-256 `18D0C52EBFD96E9E941C818CD207D2825AD67BBEF4BEEA86C5555BAD14F39E18`.
Лог подтверждает запись JSON на кадре `19137`. Нативная трасса
содержит кадры `19135–19137`, по 37 строк диагностики. В каждом
кадре девять пар «вход в stream / вход в draw». Lua подтверждает
порядок radial → отражение → основной мир, по три поверхности
`PlayerCar_Sword2 #218` на выполнение объекта.

| Surface → ObjectData | Вершины / треугольники | `COLOROP` stage 0 | Emissive RGB на основном draw в кадре `19135 → 19136` |
|---|---:|---|---|
| `#233 MainDeck → #234` | 199 / 178 | `10 SUBTRACT` | `(1.000, 1.000, 1.000) → (1.000, 1.000, 1.000)` |
| `#249 FlareFins → #250` | 233 / 152 | `5 MODULATE2X` | `(1.410, 1.298, 0.410) → (0.728, 1.213, 0.872)` |
| `#265 Canopy → #266` | 78 / 68 | `4 MODULATE` | `(1.330, 1.218, 0.330) → (0.648, 1.133, 0.792)` |

У всех 27 вызовов фактически привязаны `XYZ | NORMAL | TEX3`
(`FVF=0x312`, stride 48, offset 0), vertex/index buffers и одна и
та же текстура `s0`. У вызовов `TRIANGLELIST` совпадают числа
из таблицы §11.1. Аргументы stage 0 у трёх поверхностей совпадают
(`COLORARG1=DIFFUSE`, `COLORARG2=TEXTURE`), а операции различаются.
`ALPHAOP` stage 0 и `COLOROP` stage 1 имеют значение `DISABLE`.
Показания относятся к этому заезду и состоянию при входе в
`DrawIndexedPrimitive`.

Во всех вызовах `ALPHABLENDENABLE=0`, `BLENDOP=ADD`, `ZENABLE=1`,
`ZWRITEENABLE=1`, `ZFUNC=LESSEQUAL`, `ALPHATESTENABLE=0`,
`LIGHTING=1`. В radial активна пара `ONE/INVSRCCOLOR`, в отражении
и основном мире — `SRCALPHA/INVSRCALPHA`. Нативные значения
сходятся с Lua-выборками у первого stream. Совпадение FVF до setup
и у draw в данном захвате естественно для одинакового формата
контрольных мешей, а фактическую привязку устанавливает тело stream.

Во всех трёх проходах совпадают RT и depth. Указатель depth
совпадает и перед HUD, при этом Lua каждый раз видит обе команды
очистки Z после корпуса. Сравнение указателей здесь не может
выбрать основной проход или подтвердить сохранность depth.
Для фазы 2 различать путь исполнения и выдавать актуальную
операцию цветовой стадии вместе с данными поверхности. Для фазы 4
проверять доступную глубину и перекрытие в отдельном проходе.
Этот захват покрывает Normal на Pointman Elite. Сравнение с
Minimalist, другими экранными режимами и непрозрачным поздним
перекрытием относится к приёмке эффектов.

### 11.6. Маркеры проходов и адрес геометрии

Классификация фазы 2 использует вложенные вызовы каналов класса
`ChannelCaller`. Общая область — `XX_StartHere #45 Do_RenderGameWorld`.
Для основного прохода используется `RenderCommon #1 Do_RenderPlayer`.
Обращения к нему через Import в Normal и Minimalist отмечают основную
отрисовку внутри мира. В `Render_IndustrialTunnel` используются
`#3907 Do_RadialBlurRender`, `#6949 Do_RenderPlayerCarReflection` и
`#1600 Do_RenderBloomPass`. Если специальная ветвь доходит до
`Do_RenderPlayer`, её метка сохраняется. Остальные ветви получают
`unknown`. Проверяются индекс, имя и класс точки входа. Присутствие
маркера bloom не доказывает, что в эту ветвь входит геометрия корабля.

CgrPy подтвердил экспорты `HighPoly.dll`, а декомпиляция в IDA 9.3
подтвердила возвращаемые поля. `A3d_Channel::GetChannelIDIndexNr`
на RVA `0x8750` читает `this+0x14` (в анализируемой базе адрес также
имеет имя `A3d_Tread::GetClassID`). `A3d_Channel::GetChannelGroup`
на RVA `0xAE90` читает `this+0x54`. `A3d_ChannelGroup::GetChannelGroupFileName`
на RVA `0x95D0` возвращает имя из `this+0x2C`. Индекс используется только
после проверки, что соответствующий слот группы указывает на этот канал.
Для пробы `PlayerCar_Sword2.cgr #234` идентифицирует геометрию
`MainDeck` по связи `Surface #233 → ObjectData #234` из §11.1.

### 11.7. Граница повтора draw для маски

В копии существующей базы `21A8923D-B908-4104-AE88-B6718D8A8678.dll.i64` в IDA 9.3
повторно проверен Hex-Rays `0x10003920`. Индексированный triangle list вызывает
слот устройства 82 на `0x10003C18` после привязок на `0x10003B4B`,
`0x10003B66` и `0x10003B76`. После draw ветка `0x10003C40` может вернуть
текстурные трансформации к единичным, поэтому захват привязан к уже
установленному перехвату `DrawIndexedPrimitive`, сразу после успешного исходного
draw, пока движок ещё не вернулся в `StreamVertexData`. Сохранять или повторно
вызывать CGR-ветку для этой операции не требуется. Параметры примитивов и
привязки используются синхронно и не выносятся за пределы D3D-вызова.
[Устройство потоков Direct3D 9](https://learn.microsoft.com/en-us/windows/win32/direct3d9/setting-the-stream-source).

CgrPy `query dec Render_IndustrialTunnel 1934 --depth 2` подтверждает условную
очистку Z перед композицией bloom и вложенную ветвь `#1659`. Запросы
`query dec Render_IndustrialTunnel 1920 --depth 2`, `query dec RenderCommon 2 --depth 2`
и `query dec RenderCommon 2605 --depth 3` показывают, что поздний штатный вызов
плиток выставляет `TransparentTiles?=1`, то есть выбирает `puzzleBlockFilled`,
а не ветвь `puzzleblock_noTransparency`. Такую плитку нельзя считать проверкой
позднего непрозрачного перекрытия. Срок жизни привязок и содержимого depth для
отложенного повтора у поздней границы ещё не подтверждён.

После `Do_RenderPlayer` в `Render_IndustrialTunnel #905` также идёт `#2070`,
который вызывает `TrafficHusks::Do_Render`. `render chain TrafficHusks 13`
даёт `TrafficHusk #13 → Surface #16 → ObjectData #17`. У поверхности
`#16` сохранены `SUTR=1`, `ZBUF=0`, `ZBWR=1`, `ALPR=0`. Поэтому `TrafficHusk`
тоже не подходит как подтверждённый поздний непрозрачный окклюдер.

### 11.8. Блоки буфера Pointman и порядок композиции

`query dec SpecialPurpose 420 --depth 7` ведёт от `Do_PointmanElite` в
`Do_CutPaste #177` и показывает `PointmanBuffer Table #1045` с ограничением
размера очереди. `query dec CopyPasteBuffer 1 --depth 6` показывает обход
`PointmanBuffer.Blocks[Index]` и выбор `#384` для обычного блока или `#391`
для powerup. `render chain CopyPasteBuffer 51` ведёт от `Primitive Object #51`
к поверхности `#66`. Его позиция привязана к `Player::CarBodyMotion` с
подъёмом над кораблём и смещением по индексу в буфере. Через `cgr.cache.load_project()`
у обычного блока `#51 → #66` и значка `#18 → #33` прочитаны одинаковые флаги
`SUTR=0`, `ZBUF=0`, `ZBWR=1`, `ALPR=0`. Это поздние непрозрачные поверхности с
включёнными Z-тестом и Z-записью по декодированию §11.4.

`query dec Render_IndustrialTunnel 1320 --depth 2` и
`query dec Render_IndustrialTunnel 7357 --depth 2` показывают, что вызов
`RenderCommon::Do_RenderPlayer` предшествует `#6972 Do_RenderCopyPasteBuffer_DumptyPointman`
в Normal и Minimalist. В Normal после `#6972` также идут `#2142 Do_RenderBloom`
и `#3785 Do_FullSceneRadialBlur`. `query dec Render_IndustrialTunnel 3786 --depth 4`
и `query dec Render_IndustrialTunnel 6792 --depth 3` показывают переход к GUI-камере
и draw `RadialBlurOverlay` по условию. Этот порядок позволяет штатному radial
накладываться на уже нарисованные блоки буфера, как наблюдал владелец.

### 11.9. Входы металлического материала у фактического draw

`render chain PlayerCar_Sword2 218` в CgrPy подтверждает связку
`#233 MainDeck → #234 Vertex Data`. Нативный захват в §11.5 даёт
`FVF=0x312` (`XYZ | NORMAL | TEX3`), stride 48 и отсутствие `DIFFUSE`.
Материал использует только `POSITION0` и `NORMAL0`.

В копиях существующих баз IDA 9.3 проверены `3237CF29 0x1BC0` и
`21A8923D 0x1950/0x31C0/0x3920`. `Surface` передаёт геометрии 64 байта
матрицы на `0x1F17`, затем вызывает её на `0x1F2C`. Геометрический
слот `SetWorldMatrix` на `0x31C0` копирует матрицу в поле объекта.
На входе в `StreamVertexData` это поле само по себе не доказывает актуальную
привязку `D3DTS_WORLD`. Штатная ветвь выставляет реальный FVF и буферы на
`0x3B4B/0x3B66/0x3B76`, затем вызывает `DrawIndexedPrimitive` на `0x3C18`.
Поэтому контракт материала опирается на состояние устройства у фактического
draw, а не на адрес кеша матрицы канала или на FVF предыдущей поверхности.
[Сопоставление FVF с декларацией в Direct3D 9](https://learn.microsoft.com/en-us/windows/win32/direct3d9/mapping-fvf-codes-to-a-directx-9-declaration).

### 11.10. Основной трафик и отражение блока

CgrPy использовал кеш исследовательской копии `Audiosurf_Steam`.
В Normal (`Render_IndustrialTunnel #1320`) и Minimalist (`#7357`)
основной трафик вызывается через `#6434 RenderTraffic → #521` (Import
`RenderCommon::Do_RenderTraffic`). Далее `RenderCommon #3 → #4 →
#5194 → #4325 Do_RenderBlockCarrierTraffic`. В этой ветке видимый
`#4339 BlockCarrierTruck_11` и отражённый
`#5489 BlockCarrierTruckReflection_11` используют общие `#4342 Traffic Model`
и `#4368 TransitionBlock_Objectdata`, когда выбран индексный меш.
`query users Do_RenderTraffic` нашёл один Import `#521`.

У `#5489` единственный прямой родитель `RenderCommon #152 If`, порт 1.
Условие проверяет `XX_WindowState::RoadVisible?`. Сам `#152` вызывается
из `#5495`, где проверяются расстояние, тип трафика и детализация.
У `#4339` другие родители. Таким образом, вход в `#6434` подтверждает
ветку трафика, а вложенный `#152` выделяет отражение, даже если цели
у обоих вызовов окажутся общими. Проверенные GUID типов `#6434`
и `#152` — `9E2350D9-A93D-4CC1-BCCE-930A60AF14A4` и
`83783433-179C-4997-A4A5-C6F820CBFDB6` соответственно. Допуск новых
захватов закрывается, если хук `#152` недоступен. Публичный
`render_pass()` для трафика и отражения сохраняет `"unknown"`.

В обоих пресетах дорожная ветка `#523 Do_RenderRoad →
#144 Do_RenderRoadSurface → #158 Lvl7_ExtruderRoadSurface` идёт после
`#6434` и содержит контрольный объект `#7477 ZZRoadSurfaceWhite`.
Путь `XX_StartHere #24 → #45 → #3569 → #2 Do_GUI` помещает pre-HUD
после мира. Это порядок ветвей CGR. Подтверждение фактического порядка
на кадре и сопоставление активных цветовой цели, depth и viewport
для этих объектов требуют игрового trace.

```text
query dec Render_IndustrialTunnel 1320 --depth 2
query dec Render_IndustrialTunnel 7357 --depth 2
query dec Render_IndustrialTunnel 6434 --depth 2
query dec Render_IndustrialTunnel 523 --depth 3
query dec Render_IndustrialTunnel 184 --depth 2
query users Do_RenderTraffic
query dec RenderCommon 4325 --depth 6
query dec RenderCommon 152 --depth 2
query parents RenderCommon 4339
query parents RenderCommon 5489
render chain RenderCommon 4339
render chain RenderCommon 5489
```

**Игровая трасса 2026-12-20.** `scripts-2026-12-20_16-34-43.log`,
диагностическая DLL SHA-256
`F44E48541AB7F18588610F0BC6076A678F5682E812E586A18B31CF0B0AB074E9`.
Лог содержит 32 выборки блока, 26 парных выборок у исходного индексного
draw с запросом маски, 16 выборок отражения, 32 выборки дороги и 32
выборки pre-HUD. Например, на кадрах 35712 и 35952 порядок
`B4339 → DrawIndexedPrimitive → B5489 → #7477 → pre-HUD`.
Индексная выборка снимается после исходного вызова и до replay маски.
Выборки отражения и дороги сняты на входе в соответствующий объект.

Все 138 выборок используют RT `0x1c6d9320` (`A8R8G8B8`) и depth
`0x1c6d91e0` (`D24S8`), обе `2560×1369` без MSAA, с viewport
`0,0 2560×1369`. Очередь маски на отражении отвергнута в кадре 35526.
Порядок и идентичность поверхностей здесь подтверждены в одном
оконном прогоне. Содержимое Z и графический пресет трасса не записывает.
[Визуальные наблюдения](lua-directx-api-10-polish.md#результат-игрового-прогона-фазы-1).

### 11.11. Буферы меша #4368

22 декабря сверены CGR исследовательской копии через CgrPy и DLL
ObjectData через IDA 9.3 MCP. SHA-256 DLL `21A8923D-B908-4104-AE88-B6718D8A8678.dll`
совпадает с активным Steam `69ACB396E73FADD2C319D167F4FE35FC266241523D210AB204A5911D46B3BFB8`.
Исходная `.i64` не менялась. Ниже адреса относительно базы DLL `0x10000000`.

- `query dec RenderCommon 4342 --depth 3` показывает выбор между
  `Primitive #6011` и `TransitionBlock_Objectdata` по `Traffic.isChainMax`.
  `query dec RenderCommon 4368 --depth 1` определяет тип `3D ObjectData`.
  `query users TransitionBlock_Objectdata` находит дополнительные импорты,
  поэтому для основного трафика по-прежнему нужен фильтр ветки и объекта.
  `cgr.mesh.Mesh.from_channel` показывает `FVF=0x112`, `POTY=4`, 100
  позиций, нормалей и пар UV, 360 16-битных индексов в диапазоне `0..99`.
- `LoadChannel` `0x4140` хранит позиции, нормали и UV0 в отдельных
  CPU-массивах `this+0x9C`, `+0xA0`, `+0xA4`. Указатели на индексы
  `u16/u32` лежат в `+0x8C/+0x90`, их количество в `+0x94`, число вершин
  в `+0x98`. `CreateVertexBuffer` `0x1BC0` собирает FVF и stride по
  наличию массивов (`+0xB8/+0xB4`). Там же временно упаковывает вершины,
  копирует их в VB и освобождает временный массив (`0x1F25`, `0x1F3B`).
  В конце `0x2164` вызывает `SetTimeStamp`, а CPU-массивы остаются у канала.
- `CreateVertexBuffer` на `0x1D4A` запрашивает `D3DPOOL_DEFAULT`, Usage
  берёт из `this+0x18C` (`0x8`, `D3DUSAGE_WRITEONLY`, по умолчанию в
  конструкторе `0x38FA`). На `0x1F79` создаёт IB с `D3DFMT_INDEX16`,
  `WRITEONLY`, `DEFAULT` и загружает CPU `u16` (`0x2011`). Ветвь
  `INDEX32` находится на `0x20A2`. Указатели на VB/IB хранятся в
  `+0x84/+0x88`, их освобождает `InvalidateDeviceObjects` `0x2180`.
- `StreamVertexData` `0x3920` при необходимости заходит через слот 65
  в `SetDataToStream` `0x1AF0`. Эта функция при отсутствии готового
  буфера вызывает слот 24 `CreateVertexBuffer`. Для готового меша
  она выставляет FVF, stream 0 с offset 0 и IB. Повторный путь после
  проверки видимости (`0x3B4B`–`0x3B76`) делает те же привязки.
  TRIANGLELIST в `0x3C18` использует `BaseVertexIndex=0`,
  `MinVertexIndex=0`, `StartIndex=0`. В обоих путях `StreamVertexData`
  готовые VB/IB заново не загружает. Обобщать это на производные классы
  или внешних потребителей буферов без проверки нельзя.

**Игровая трасса 22 декабря.** `scripts-2026-12-22_16-46-29.log`,
кадры `17198..20918` с шагом 120. Хэш установленной DLL совпал с
диагностической сборкой `C1EFD502…`. Все 794 draw, по 23–25 на каждый
из 32 кадров, использовали одни VB `2AF92A40` и IB `2AFFF0A0`.

| Поле | Результат |
|---|---|
| FVF, stream 0 offset, stride | `0x112`, `0`, `32` |
| BaseVertexIndex, MinVertexIndex, NumVertices, StartIndex, PrimitiveCount | `0, 0, 100, 0, 120` |
| VB | 3200 байт, `D3DUSAGE_WRITEONLY`, `D3DPOOL_DEFAULT` |
| IB | 720 байт, `D3DUSAGE_WRITEONLY`, `D3DPOOL_DEFAULT`, `D3DFMT_INDEX16` |
| После дороги | В device привязаны `2AE622A0` и `2B007E40`. Захваченная пара прошла `GetDesc` во всех 32 выборках. |

Выборка подтверждает общие ресурсы и разные активные привязки между
фазами. Повторный draw должен явно привязать захваченный VB/IB под
восстанавливаемым состоянием. Содержимое буферов между фазами трасса
не считывала, успешность фактического повторного draw ещё не проверена.

### 11.12. Маршруты дороги, разметки, бортов и плиток

Проверено 2026-12-23 через CgrPy по `Audiosurf_Steam` (кеш проекта, 157
групп, 0 ошибок разбора) и IDA Pro 9.3 MCP для временной копии
`TuneWall.dll`. Все индексы ниже — каналы `Render/Render_IndustrialTunnel.cgr`
(`3CA58A79-2386-414A-8063-E3AACD20DAA6`), если не указана другая группа.
Типы: `ChannelCaller` — `9E2350D9-A93D-4CC1-BCCE-930A60AF14A4`, `If` —
`83783433-179C-4997-A4A5-C6F820CBFDB6`, `3D Object` —
`10C20C0A-7A55-4084-8676-95E5699BCEC2`, `Surface` —
`3237CF29-DB73-47D8-B4B9-A6CE2E1E60F1`, `Tune_Wall` —
`8E29E1D5-9B4F-4A55-B72D-29ED84E05FE2`, `ChannelSwitch` —
`B6225961-01DA-463D-B5F7-3AD6541F5BD8`, `3D ObjectData` —
`21A8923D-B908-4104-AE88-B6718D8A8678`.

#### Дорога

```
#523 Do_RenderRoad
  → #6240 If (XX_WindowState::RoadVisible?)
    → #144 Do_RenderRoadSurface → #184 → #158 Lvl7_ExtruderRoadSurface
      → #216 Do_CalculateCirclePoints / #7477 ZZRoadSurfaceWhite
        → #7485 Surface → #2073 ChannelSwitch (StartGroup::Detail)
          → case 0 #2071 Tune_Wall (400 строк), case 1 #2132 Tune_Wall (1500),
            case 2 #181 RoadSurface (2300)
```

`#7477` — `3D Object`, `#7485 Surface` с `SUTR=1`, `SUSB/SUDB=5/6`,
`ZBUF=0`, `ZBWR=1`, `ZBI2=0`; материал `#7480`, текстура `#5674
WhiteSquare64.jpg`. `#523` имеет только родителей `#905` (rp31) и `#7357`
(rp9), а `#144` — только `#6240` внутри `#523`. Новый маркер захвата —
`#144` (`road_surface_scope`), назначение — выход `#523` (общий с трафиком
dest; диспетчер сначала выполняет очередь дороги, затем очередь трафика).
`k_world_stage_exclusions` исключает трафик, отражение,
radial, player reflection и bloom.

Дубликат `#7516 ZZRoadSurfaceWhite` (тот же `#2073/#181`) принадлежит
`#7506 Do_RenderSolidRoad` и рисуется только в bloom pre-pass Normal
(`#1600 → … → #7562 → #7506`), поэтому в область не входит. Единственный
достижимый прямой вызов `Tune_Wall` без `3D Object` — `#5067
RoadCliffExtended`: цепочка `#108 Do_RenderRoadclif → … → #7367 OneTime →
#5067` (и та же в bloom); `OneTime` однократно вызывает child и выставляет
байт `+0x7C` (разбор `8BB8F3A3-…dll`, RVA `0x10D0`), поэтому это не
per-frame draw, а object-hook его не видит. `#5067` также входит в
поверхности `#5070` и других cliff-объектов; `object3d_ch` не покрывает
прямой вызов, и в маршруты он не включён.

#### Разметка и борта

`#1027 Do_LaneLines` вызывается из `#905` (шаг 20) и `#7357` (шаг 4).
Порядок: `#1240 IT_LaneLine1 → #7486 IT_LaneLineLeft → [#1353 IT_LaneLine3
при SpecialPurpose::NumLanes==4] → #1191 IT_LaneLine3 → #1036 IT_LaneLine4`.
Все пять — `3D Object`; геометрия — Tune_Wall через switches:

| Объект | Surface | Флаги | Switch → LOD (0/1/2) |
|---|---:|---|---|
| `#1240` | `#1280` | SUTR 0, 5/6, ZBUF 0, ZBWR 1 | `#2098` → `#2097` / `#1252` / `#1252` |
| `#7486` | `#7487` | SUTR 0, 2/2, ZBUF 0, ZBWR 1 | `#2102` → `#2101` / `#5118` / `#5118` |
| `#1353` | `#1393` | SUTR 1, 5/6, ZBUF 0, ZBWR 1 | `#2106` → `#2105` / `#1365` / `#1365` |
| `#1191` | `#1231` | SUTR 1, 5/6, ZBUF 0, ZBWR 1 | `#2110` → `#2109` / `#1203` / `#1203` |
| `#1036` | `#1081` | SUTR 0, 5/6, ZBUF 0, ZBWR 1 | `#2114` → `#2113` / `#1049` / `#1049` |

Область захвата и назначение — сам `#1027` (выход в `#905`/`#7357` даёт
`world`). Все поверхности запрашивают Z-тест и запись; `#1191/#1353`
рисуются в transparent-проходе (`SUTR=1`).

Борта: `#967 Do_ShoulderLines → #6239 If RoadVisible → #969 → #524 →
#6405 WhiteSkin → #5693 Do_WhiteSkinBorder → #5713 SolidPipe_Rail,
#6423 SolidPipe`. Port2 объектов — `ChannelSwitch` по
`StartGroup::WhiteBackground?` (`#6383`: `#6377/#5714`; `#6977`:
`#6976/#6424`), все поверхности opaque (`SUTR=0`, 2/2 неактивен),
`ZBUF=0, ZBWR=1` (у `#5714/#6424` `ZBI2=-0.0`), материал `#5728`, текстуры
`#6387/#6390`. Геометрия: `#7385` для `#5713` → при Detail 0/1/2
`#5711/#5708/#5734`, при `MinimalDetail?` — `#7436` (200 строк, RowSize 2);
`#7421` для `#6423` → `#6421/#6418/#6445` или `#7420`. Область и
назначение — `#967`. В Normal выход `#967` (шаг 23) находится до трафика,
отражения и дороги; в Minimalist (шаг 10) — после дороги и до игрока.
Глубина в точке поэтому различается пресетами.

`#4400 Do_RenderRoadSupports` — `ChannelCaller` с 0 детей; вызывается
только из `#905` (шаг 12). В Minimalist отсутствует. Draw нет.

В `#905` последний Z-clear перед `#1027/#967/#523` — шаг 15 (`#6642`);
следующий — шаг 48 (`#2142`, два Z clear внутри bloom). В `#7357` Z-clear
только на стартовом `#0 ClearScreen` и в опциональной ветке зеркал Freeride
в конце. Внутри `#1027/#967/#523/#144` Z clear нет.

#### Плитки и transition blocks

`#1920 Do_RenderPuzzleBlocks` вызывается безусловно из `#905` (после
`#6972`, шаг 37/49) и `#7357` (шаг 13/21); других родителей нет. Внутри:
`#520 → RenderCommon #2 → #5975 If (NotFlashVideo? && !Freeride?) →
TransparentTiles?:=1 → #1612 → #155 → #437 If ShowPuzzle? → #1322 →
#6107/#6111/#6108/#6115`, four batch objects in call order:

- `#3573 TileIcon_TuneForest1 → #3600 Surface → #3691 Tune_Forest` (block 0);
- `#3692 TileIcon_TuneForest3 → #3802 → #3905` (6/8);
- `#3970 TileIcon_TuneForest2 → #3973 → #4076` (12/16);
- `#4141 TileIcon_TuneForest4 → #4144 → #4247` (18/24).

Каждая поверхность: `SUTR=1`, `SUSB/SUDB=5/6`, `ZBUF=0`, `ZBWR=1`,
`ZBI2=-0.0`, материал с белым emissive, общая текстура `PuzzleGridTexture`
(`#5453`); цвет вершинный (`FetchColorByID_NoParameter`). `Tune_Forest`:
`VRCO=0x40`, `VRFL=0x142` (`XYZ | DIFFUSE | TEX1`, без `NORMAL`),
`POCO=0x60` (96 `uint16`), `POTY=4`, stride 24, 16 спрайтов; `UpdateBuffer`
сортирует спрайты и пишет VB через `D3DLOCK_DISCARD`. LOD-веток Detail в
поддереве плиток нет; четыре полосы меняют только base block ID. Normal
bloom pre-pass (`#1636 → #3527/#1637`) рисует те же четыре объекта и
`#3528` transition blocks вне `#1920`; область маршрута `#1920` их
исключает.

Внутри `#1920` также `#1923 → RenderCommon #3528 → #4369 Do_TrafficLight
(Point Light) → #177 ForLoop по TB_Alive? → #2608 zzTransitionBlockOutline →
#2609 Surface (opaque, ZBUF=0, ZBWR=1) → #4368 TransitionBlock_Objectdata`
(100 верт./120 треуг., `0x112`, INDEX16). `#182 zzTransitionBlock` под
orphan `#2607`, `#1183 Collectible_OnTransitionBlock` в недостижимой
`#1153`, `#4366` без родителей. `#2143 Do_RenderTileNumbers → #2144 →
#4519` — пустой `ChannelCaller` (один placeholder link); `#4521 TileNumbers`
(`3DTextFromTexture`) без родителей, то есть в текущем графе номеров нет.

Предупреждение о дубликатах: `#520` и `#1923` — import-заглушки с внешними
именами; `RenderCommon` содержит `Do_RenderPuzzleBlocks` `#2` (wrapper над
`#155`) и `Do_RenderTransitionBlocks` `#3528` (wrapper над `#177`). CgrPy
`Project.imports`/`render callers` выбирают первый по имени (`#155`, `#177`),
но wrapper/parent-структура и `CHIT=1` на `#2/#3528` (0 у `#155/#177`;
проектно 1258 дубликатов имеют ровно одного кандидата с `CHIT=1`) указывают
на `#2/#3528`. Семантика `CHIT` в журналах не декодирована, поэтому это
статический вывод, а не native-трасса. Маркер маршрута стоит на `#1920` и
не зависит от разрешения пары: обе ветки входят в него.

#### Машина игрока — общий маршрут (все модели)

`RenderCommon #1 Do_RenderPlayer` (`#484 → #273 → #2967 + #5675 → #5973 →
#5882 → PlayerCar #154 → #3/#188 → выбранный entry`) — единственная входная
точка всех основных моделей; поэтому маршрут один, без отдельного маркера
модели. Захват — `world | player_scope`, обязательный маркер — `player_scope`
(он же назначение), исключения — `k_world_stage_exclusions` (traffic,
traffic_reflection, radial, player_reflection, bloom). Назначение — выход
`RenderCommon #1`: после всей модели и до `#4759 Do_Thrusters`,
`#6972 CopyPasteBuffer`, `#1920`, `#2143`. После `#1`: Normal — `#4759`,
`#6972`, `#1920`, …; Minimalist — `#4759`, `#1920`, `#2063`, `#6970`,
`#4486`, `#6972`, …. Выход `#4759` — после прозрачной тяги, поэтому
отвергнут. `meshes` для моделей пуст: 14 PVT-достижимых — `0x312`/48 или
`Tune_Thruster`, у Skinny и Portal Mode `0x112`, но live-трассы VB/IB и
записей нет. Все 16 ветвей `PlayerCarType`, Portal Mode, `isMechMode`,
`useClone?`, прозрачные панели и отражение/radial/меню — в §11.13.

#### Буферы, устройство, что остаётся live

- `Tune_Wall` и `Tune_Forest` — процедурные наследники
  `Aco_DX8_ObjectDataChannel`; их `CallChannel`/`UpdateBuffer` перестраивают
  геометрию. IDA (временная копия `TuneWall.dll`, SHA-256
  `431C6A3FB48B05460FC81E407E05100A9E38E287FBF4C88A99E0DB0FAA0A79AD`):
  `Aco_Tune_Wall::CallChannel` RVA `0x3120` вызывает `UpdateBuffer` RVA
  `0x32F0` (слот `[78]`/`+0x138`), `InitializeBaseClassBuffers` `0x2320`
  (слот `[79]`/`+0x13c`) и базовый `StreamVertexData` через слот `[22]`
  (`+0x58`); `UpdateBuffer` строит массивы из child-портов. Исходная база
  IDA не изменялась. Поэтому `k_traffic_meshes` остаётся единственной
  allowlist-парой; новые маршруты используют `meshes = {}`.
- Живые RT/depth/viewport для дороги, разметки, бортов, плиток и выхода
  `RenderCommon #1` не снимались. Из §11.10: трафик, отражение, дорога и
  pre-HUD в одном прогоне имели RT `0x1c6d9320` (`A8R8G8B8`), depth
  `0x1c6d91e0` (`D24S8`), `2560×1369`, viewport `0,0 2560×1369`, без MSAA;
  §11.4/11.5: main/radial/reflection игрока — те же указатели RT/depth.
  Для новых маршрутов это ожидание; `queue_postprocess`/`dispatch_postprocess`
  сверяют RT, depth, viewport и `MinZ/MaxZ` в рантайме и отбрасывают очередь
  при несовпадении.
- Статически поверхности дороги/разметки/бортов/плиток запрашивают Z-тест и
  Z-запись (`ZBUF=0, ZBWR=1` из §11.4), и между их draw и точкой возврата нет
  Z clear/смены RT. До подтверждения live-пробой это не доказывает ни
  содержимое Z, ни прохождение Z-теста на реальных перекрытиях.
- Открытые пункты: live-подтверждение импортов `#1920` (`#2/#3528`),
  фактических draw/FVF/строк, видимости и перекрытий; Normal bloom on/off и
  Z clear `#2142`; 4 полосы; `WhiteBackground?`; Minimalist; отражения и
  меню; Reset/Alt-Tab/fullscreen/смена пресета/перезапуск заезда.

Команды воспроизведения (CgrPy):

```text
query dec Render_IndustrialTunnel 523 --depth 8
query dec Render_IndustrialTunnel 144 --depth 4
query dec Render_IndustrialTunnel 6240 --depth 2
query parents Render_IndustrialTunnel 523 144 6240 1027 967 1920
query dec Render_IndustrialTunnel 1027 --depth 5
query dec Render_IndustrialTunnel 967 --depth 7
query dec Render_IndustrialTunnel 2073 --depth 2
query dec Render_IndustrialTunnel 5705 6416 7385 7421 --depth 2
query dec Render_IndustrialTunnel 1920 --depth 3
query dec RenderCommon 2 155 1322 --depth 3
query dec RenderCommon 3528 177 --depth 3
query dec RenderCommon 4519 4521 --depth 2
query dec RenderCommon 1 --depth 6
query dec PlayerCar 154 202 198 --depth 2
query dec PlayerCar_EraserElite 74 172 176 --depth 2
render chain Render_IndustrialTunnel 7477
```

Полная матрица покрытия, записи маршрутов, проба и сценарий игрового
теста — [lua-d3d-postprocess-routes.md](lua-d3d-postprocess-routes.md).

### 11.13. Все 16 ветвей `PlayerCar` и Portal Mode

Перепроверено 2026-12-23 через CgrPy обходом всех 16 entry-импортов
`PlayerCar #3` (и `PlayerCar_Sword::Do_RenderPG #397`) по всей достижимой
графовой ветке, с разбором Surface-флагов, `Mesh.from_channel` и типов
геометрии. Полная таблица с объектами, поверхностями, FVF и прозрачностью —
[lua-d3d-postprocess-routes.md §2.3](lua-d3d-postprocess-routes.md#23-машина-игрока--все-модели);
здесь — сводка для маршрута.

`PlayerCar #154 Do_Render` выбирает ветку через `#184 → #3/#188`:
`#188(SpecialPurpose::isMechMode)`: при 0 — `#195 → #135(StartGroup::PlayerVehicleType)`,
при 1 — `#203 → #169` = **2 (Beatmobile)**. Значения `#135` по PVT
(0–18): `9,13,7,4,12,5,0,0,2,11,8,14,15,0,13,5,10,6,0`; отсюда PVT→PCT:
0→9, 1→13, 2→7, 3→4, 4→12, 5→5, 6→0, 7→0, 8→2, 9→11, 10→8, 11→14,
12→15, 13→0, 14→13, 15→5, 16→10, 17→6, 18→0. (В
`reversing-journal-gameplay.md` для PVT0 указана Rocket2; граф даёт PCT9 →
`PlayerCar_Sword3`; расхождение журнала, не маршрута.) `PortalMode?` в `#154`
вызывает `PlayerCar_Sword::Do_RenderPG #397` вместо switch;
`Freeride? && FreerideType==1` пропускает `#154`; `useClone?` повторно рисует
Boomer/Boomer2/Beatmobile и их встроенные `Tune_Thruster`-объекты.

Сводка по веткам (числа — уникальные достижимые каналы; объекты/поверхности):

| PCT | entry | PVT | Obj/Surf | геометрия | прозр. | главный объект |
|---:|---|---|---:|---|---:|---|
| 0 | `PlayerCar_Rocket2::Do_Render #433` | 6,7,13,18 | 13/15 | 15 OD `0x312` | 0 | `#1 Rocket2_StaticFront` |
| 1 | `PlayerCar_Skinny::Do_Render #74` | — | 4/4 | 4 OD `0x112` | 0 | `#1 Cockpit`; PVT не выбирает PCT1 |
| 2 | `RenderCommon::Do_RenderBeatmobile #2870` | 8, mech | 9/9 | 16 Tune_Thruster | 7 | `#4724 PlayerTubeCar1`, `#5101 CloneCar_DynamicTube` + 7 ThrusterObjectInner |
| 3 | `RenderCommon::Do_RenderPlayerSlug` | — | 0 | нет канала | — | мёртвая ветка |
| 4 | `PlayerCar_Ovol::Do_Render #74` | 3 | 9/36 | 36 OD `0x312` | 0 | `#473 Ovol` |
| 5 | `PlayerCar_Sword::Do_Render #74` | 5,15 | 10/26 | 26 OD `0x312` | 0 | `#285 Sword` |
| 6 | `PlayerCar_Rocket::Do_Render #74` | 17 | 13/30 | 30 OD `0x312` | 0 | `#40 RocketCar` |
| 7 | `PlayerCar_DragWarp::Do_Render #74` | 2 | 11/13 | 13 OD `0x312` | 0 | `#314 DragWarp` |
| 8 | `PlayerCar_Sword2::Do_Render #357` | 10 | 10/13 | 13 OD `0x312` | 0 | `#281 sword2` |
| 9 | `PlayerCar_Sword3::Do_Render #357` | 0 | 10/13 | 13 OD `0x312` | 0 | `#62 Sword3` |
| 10 | `PlayerCar_Ovol2::Do_Render #76` | 16 | 9/18 | 18 OD `0x312` | 0 | `#473 Ovol2` |
| 11 | `PlayerCar_Boomer::Do_Render #74` | 9 | 17/29 | 22 OD `0x312` + 14 Tune_Thruster | 21 | `#41 Cockpit` + 7 ThrusterObjectInner |
| 12 | `PlayerCar_Vegas::Do_Render #338` | 4 | 10/11 | 11 OD `0x312` | 0 | `#1 VegasCar` |
| 13 | `PlayerCar_Boomer2::Do_Render #386` | 1,14 | 18/20 | 13 OD `0x312` + 14 Tune_Thruster | 15 | `#1 Boomer2` + 7 ThrusterObjectInner |
| 14 | `PlayerCar_RocketPro::Do_Render #433` | 11 | 16/21 | 21 OD `0x312` | 0 | `#537 MonoProCockpit` |
| 15 | `PlayerCar_EraserElite::Do_Render #74` | 12 | 11/16 | 16 OD `0x312` | 0 | `#81 EraserEliteCar` |
| — | `PlayerCar_Sword::Do_RenderPG #397` (Portal) | любой PortalMode | 3/31 | 31 OD `0x112` | 0 | `#357 PortalGun.3ds`, `#566 PortalGun_2_Open.3ds`, `#616 SurferBoard.3ds` |

Итого в `#154`: 170 вхождений `3D Object` (156 уникальных: общие 7
`Tune_Thruster` у Boomer/Boomer2/Beatmobile), 274 вхождения `Surface`
(253 уникальных), 43 вхождения/23 уникальных прозрачных Surface; Portal
добавляет 3 объекта/31 поверхность. Текущая перепроверка не воспроизводит
цифры «291 Surface / 29 прозрачных» из §5.3 — там, вероятно, иной способ
счёта вариантов switch-поверхностей; числа выше получены одним обходом по
entry.

Типы геометрии и совместимость с `capture_mesh`:

- 14 PVT-достижимых моделей — `3D ObjectData` `VRFL=0x312`
  (`XYZ | NORMAL | TEX3`, stride 48), `POTY=4`, INDEX16; исключение —
  Beatmobile, где оба корпусных объекта (`#4724`, `#5101`) и 7 внутренних
  тяг — процедурный `Tune_Thruster` (`#520/#676`, RVA CallChannel `0x1de0`
  вызывает `UpdateBuffer`/`InitializeBaseClassBuffers`/базовый
  `StreamVertexData`; `TuneThruster.dll` импортирует
  `Aco_DX8_ObjectDataChannel`), плюс Boomer/Boomer2 с такими же 7 общими
  тягами.
- Прозрачные поверхности (`SUTR=1`): Boomer — 14 аддитивных панелей корпуса
  (плюс общая Surface#25 тяг на 7 объектах =21 вхождение), Boomer2 — 8 +7
  =15, Beatmobile — 7 (только тяги). Остальные модели opaque.
- `POTY=4` у всех `3D ObjectData`; фактический indexed draw `Tune_Thruster`
  и прохождение `on_postprocess` через общий `wrap_stream` для всех моделей
  остаются live-проверяемыми (для `Tune_Thruster` `CallChannel` вызывает
  слот `[22]`/base `StreamVertexData` — тот же путь хука, что у Tune_Wall).
- `capture_mesh`/`replace` не заявляются: `0x312`/48 и Tune_Thruster не
  соответствуют `0x112`/32; у Skinny (4 объекта) и Portal (3 объекта)
  `0x112` совпадает, но VB/IB, usage/содержимое и replay не проверялись.
  `meshes` пуст.

Исключения и границы:

- Отражение (`PlayerCar #5`) и radial (`PlayerCar #1`) для всех 16 PCT —
  отдельные switch-entries (`Do_RenderReflection*`,
  `Do_RenderForRadialBlur*`); они вне `RenderCommon #1`, поэтому
  `player_scope` не входит и маршрут не выбирается.
- Меню `VehicleSelector_RenderVehicle` импортирует те же `Do_Render`
  (Boomer/Boomer2 — `Do_RenderSolo`), но без `RenderCommon #1`/world scope;
  маршрут не активируется.
- Bloom `#3446 Do_RenderPlayerCarBlack` рисует `TuneCar_Shadow #3088`, не
  модели `PlayerCar_*`; внешняя тяга `#4759` (`TuneThruster::Do`) — после
  выхода `#1`, не входит; встроенная тяга Boomer/Boomer2/Beatmobile — внутри
  `#74`/`#2870` и входит.
- Дублирование `#0 → #188` и `#154`: порты/связи проверены; `#135` — switch
  по `StartGroup::PlayerVehicleType`, `#203` — значение 2; `#3/#5/#1`
  содержат по 16 случаев. `PCT1` не выбран ни одним PVT, `PCT3` — dead.
- Live-проверка: выбор каждой модели, фактические draw/RT/depth/очереди,
  прозрачные панели, клоны, Portal Mode, Skinny (если достижима отладкой),
  отражение/radial/menu и Reset/Alt-Tab/fullscreen/перезапуск заезда.

Команды: `query dec PlayerCar 154 --depth 4`, `query dec PlayerCar 188 135 --depth 2`,
`query value PlayerCar 127 131 128 129 130 136 124 169 126 134 173 171 132 172 137 133 125 195 203 194`,
`query dec PlayerCar_Sword 397 --depth 3`, `query dec RenderCommon 2870 --depth 4`,
`query dec TuneThruster 520 676 25 --depth 2`,
`query dec PlayerCar 3 5 1 --depth 2`, Python-скрипт обхода веток
(`Temp/routes-research/enumerate_playercars.py`, локальный рабочий материал;
результат в `playercars.json`). CgrPy `query dec PlayerCar_Sword 397` и т.п.
использовались вместе с `Mesh.from_channel` для `VRFL`, `VRCO`, `POCO`,
`POTY`; `symbols TuneThruster.dll` / `disasm` — для проверки наследника
ObjectData и вызова base `StreamVertexData`.
