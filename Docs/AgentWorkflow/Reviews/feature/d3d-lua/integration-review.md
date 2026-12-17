# Интеграционное код-ревью `feature/d3d-lua`

**Дата:** 16.12.2026
**Профиль:** интеграция (профиль 2)
**Область:** незакоммиченные изменения относительно `23db471` и untracked-файлы
`framework/hlsl.*`, `lua/lua_shader.*`, `lua/prelude/direct3d.lua`.

Ревью статическое: сборки и тесты не запускались. Выводы о несовместимости harness и
генерации следуют из используемых в коде списков символов, сигнатур и алгоритма
генерации.

## Краткое резюме и вердикт

Новая функциональность в целом встроена в существующие границы: `framework/hlsl`
переиспользуется Skybox и Lua, `StateStack` опирается на `d3d9::state_scope`,
снимок файла/заголовок читается один раз до `luaL_loadbuffer`, допуск по SHA-256
проверяется в `lua_registry`, а `tw.dx` выдаётся только через отдельный фасад
окружения скрипта. Одновременно рабочее дерево не готово к слиянию:

- нативные harness-сюиты не обновлены: `ljtest` не проходит загрузку prelude и не умеет
  генерировать новые поля `api.json`, `schedtest`/`remotetest` не собираются;
- документация публичного API и протокола противоречит исходникам и сама себе;
- глобальный detour `StreamVertexData` появился в Lua-слое, ставится лениво и не
  снимается при отключении скриптов;
- часть заявленных планом проверок и UI-деталей отсутствует в дереве.

**Вердикт: изменения требуют исправлений; в текущем виде ветку нельзя сливать и
нельзя считать проверенной офлайн.**

## Находки

### Blocker 1. Нативные harness-сюиты не обновлены; `api.json` нельзя ни проверить, ни перегенерировать

**Где:**
- `TweakerPlugin/src/lua/prelude/abi.lua:27-44,147-159`
- `TweakerPlugin/harness/lua/ljtest.cxx:1820-1839,1870-1880,1962,2060-2148`
- `TweakerPlugin/src/lua/lua_sched.cxx:355,395,408,517`
- `TweakerPlugin/harness/sched/schedtest.cxx:196-267` и `harness/sched/build.bat:18-20`
- `TweakerPlugin/src/lua/lua_registry.cxx:111,162-164,177,345,553`
- `TweakerPlugin/harness/remote/remotetest.cxx:138-195` и `harness/remote/build.bat:12-14`
- `Docs/Internal/Plans/Features/LuaD3D/lua-directx-api.md:693,1050,1077`

**Что:** `abi.lua` теперь требует от хоста 17 новых точек входа `tw_dx_*` (`abi.lua:27-44`),
а unknown/missing имя сразу останавливает prelude (`abi.lua:147-159`). В
`harness/lua/ljtest.cxx` таблица `entries[]` (`2060-2148`) не содержит ни одной
`tw_dx_*`, поэтому `ljtest` падает уже на загрузке prelude. Кроме того, генератор
`k_api_describe` обходит только `_G`/общий `tw` (`1820-1839`), а `tw.dx` создаётся
только как фасад окружения конкретного скрипта (`prelude/direct3d.lua:254-268`,
`prelude/callbacks.lua:406-408`), поэтому `tw.dx.*` в описание не попадёт в принципе.
Функция `entry()` (`1870-1880`) не умеет писать `requires` и `param_types`, хотя
`Docs/scripting/api.json` они уже содержит (`api.json:118-120,149-150,289,303-304`), а
`check_api_description` сравнивает файл дословно (`ljtest.cxx:1962`).

`lua_sched.cxx` вызывает `d3d::dispatching()`, `vm::loading_owner()` и
`shader::drop_owner()`; в `schedtest.cxx` этих заглушек нет (есть только `tabs`/`storage`
`drop_owner`, `196-267`), поэтому `schedtest` не линкуется. В `lua_registry.cxx`
появились `vm::run_source`, `config::approval`, `config::revoke_absent` и `config::save()`
с `bool`; `remotetest.cxx` по-прежнему включает настоящий `lua_config.hxx` и определяет
`bool run_file`, `void set_enabled(file, bool)` и `void save()` (`138-195`) — это
конфликт объявлений и отсутствующие символы. Новых native-тестов на допуск,
`StateStack`, объектный хук, шейдерные задачи и отмену нет.

**Последствия:** документированная матрица проверок (`development.md`, раздел
«Матрица проверок») для Lua/engine/shim изменений не проходит; сгенерированные
`api.json`/`tw.def.lua` больше не воспроизводятся из prelude; утверждения плана о
прошедшем LuaJIT harness не подтверждаются деревом; регрессии в новом нативном коде
никем не ловятся.

**Рекомендация:** обновить `TweakerPlugin/harness` (заглушки `tw_dx_*`, генератор
`tw.dx`/`requires`/`param_types`, тесты допуска, DX- и шейдерных путей), зафиксировать
указатель сабмодуля, прогнать `ljtest`, `schedtest`, `remotetest` и новые сюиты и только
после этого оставлять в плане запись о прохождении.

### Major 2. Публичные мануалы и сгенерированные определения указывают неверную текущую версию API

**Где:**
- `TweakerPlugin/src/lua/prelude/core.lua:81` — `tw.api_version = 9`
- `Docs/scripting/api-reference.md:1000` — «The current version is `6`»
- `Docs/scripting/authoring.md:132` — «`twllink --new` writes the current version, `8`»
- `Docs/scripting/tw.def.lua:2,725` — заголовок `API 9`, но описание `tw.api_version` скопировано со старой версией `6`

**Что:** фактическая версия API — 9; `twllink --new` берёт её из встроенного
`api.json` (`Docs/scripting/api.json:5`), то есть пишет 9. Публичные тексты при этом
рассказывают про 6 и 8, а `authoring.md:330-331` уже требует для HLSL API 9.

**Последствия:** авторы скриптов выбирают неверный `@api` (либо получают
необоснованные предупреждения/ошибки `twllink`), документация и `tw.def.lua`
противоречат друг другу, а «API 6/8» в мануале не соответствует возможностям
плагина; для выпущенной области скриптов это ломает контракт совместимости.

**Рекомендация:** привести `api-reference.md` и `authoring.md` к API 9, описать
историю 5–9 и перегенерировать `tw.def.lua` после исправления генератора из Blocker 1.

### Major 3. Противоречие политики выпущенности и устаревшие внутренние документы протокола и `scripts.cfg`

**Где:**
- `AGENTS.md:61-62` — «Скрипты и скайбоксы не выпущены»
- `Docs/AgentWorkflow/project-principles.md:11-13` — изменено на «Скрипты и скайбоксы выпущены»
- `Docs/Internal/overlay-scripts.md:50,94` — старый формат `SCRIPT_STATE`, протокол 3, «проект не выпущен»
- `Docs/Internal/script-manager.md:57,200,408-422` — `scripts.cfg` только про выключение, нет `SCRIPT_APPROVE` и расширенного `SCRIPT_STATE`, протокол 3

**Что:** рабочее дерево меняет нормативный документ `project-principles.md`, но
корневой `AGENTS.md` и `overlay-scripts.md` остаются на противоположной позиции.
Код уже вводит `SCRIPT_APPROVE` (`lua_remote.cxx:239-247`), расширенный
`SCRIPT_STATE` (`lua_remote.cxx:329-335`, `ScriptWire.cs:108-119`), `approval.*` и
`script.*` в `scripts.cfg` (`lua_config.cxx:115-126,162-185`, `ScriptsConfig.cs:73-100`),
но ни грамматика `SCRIPT_*`, ни формат конфига, ни версия протокола (фактически 4:
`overlay_ipc.cxx:39`, `OverlayHelper.cs:50`) в этих руководствах не отражены.

**Последствия:** неразрешённое противоречие правил проекта (требует решения
владельца, а не выбора по дате файла); документация протокола не позволяет
сопровождать транспорт и формат `scripts.cfg`; две стороны и новые тесты опираются
на разные описания.

**Рекомендация:** согласовать решение о выпущенности в `AGENTS.md` и
`project-principles.md`, обновить `overlay-scripts.md`, `script-manager.md` (и при
необходимости `overlay-protocol.md`) для `SCRIPT_APPROVE`, полей состояния
`<requirements> <hash>`, строк `approval.*` и фактической версии протокола.

### Major 4. Глобальный detour `StreamVertexData` принадлежит Lua-слою, ставится лениво и не снимается при выключении скриптов

**Где:** `TweakerPlugin/src/lua/lua_d3d.cxx:313-334,552-557,578-608`;
`TweakerPlugin/src/lua/api/api_hooks.cxx:185-190,265-290`

**Что:** `lua_d3d.cxx` сам находит модуль `21A8923D-B908-4104-AE88-B6718D8A8678.dll`,
достаёт экспорт `StreamVertexData` и ставит на него глобальный Detours-хук. Хук
устанавливается из `subscribe_draw()` при первом объектном подписчике (в том числе из
обработки `on_ready`/появления группы, то есть из кадра движка), а `shutdown()`
снимает его только при остановке всего Lua-слоя. `unsubscribe_draw()` снимает
обёртку объекта и удаляет запись, но **хук функции остаётся навсегда**: после
выключения всех скриптов каждый вызов `StreamVertexData` в игре всё равно проходит
через трамплин.

**Последствия:** нарушается заявленный в плане и принципах инвариант «выключенный
скрипт не стоит ничего»: единожды включённый объектный скрипт оставляет постоянный
глобальный хук на горячем пути. `src/lua` получает собственный доступ к модулю
игрового графа и владение `HMODULE` в обход `src/engine`/`framework`, а установка
Detours-транзакции может произойти посреди кадра. (`GetModuleHandleExW` с флагами 0
сам по себе увеличивает счётчик ссылок модуля и парно освобождается `FreeLibrary`,
поэтому проблема не в удержании модуля, а в месте и времени жизни хука.)

**Рекомендация:** вынести разрешение и время жизни хука в `src/engine`/`framework`
(существующий `engine_symbols`/channel-слой), явно удерживать модуль на время жизни
хука и снимать хук, когда последний объектный подписчик ушёл (с отложенным снятием
при активном вызове), либо перейти на уже предусмотренную планом per-instance модель
`channel_shim`. Не ставить Detours-транзакцию из произвольного покадрового пути.

### Major 5. Изменения managed/UI-пути допуска не покрыты тестами и UI-стендом; части обещанного UI нет

**Где:** `TweakerUI/Models/ScriptRowViewModel.cs:145` (`RequiresDirect3D` нигде не
используется в представлениях), `TweakerUI/ViewModels/ScriptsViewModel.cs:489-565,567-623`,
`TweakerUI/ViewModels/ScriptDevViewModel.cs:595-610`;
`TweakerCore.Tests/Scripting/*` изменены только `ScriptHeaderTests`, `ScriptWireTests`,
`ScriptsConfigTests`; `Tools/UiStand` и `ScriptsOverlayBridge`-тесты/фикстуры не
менялись.

**Что:** добавлены асинхронные диалоги подтверждения (live и offline), сверка
`ConnectionRevision`, reconciliation допусков после установки, но нет тестов на
`GameScripts.ReconcileApprovals` (кроме косвенного вызова из `ScriptsConfigTests`),
на гонку «файл/подключение изменились во время диалога», на live-ответ
`SCRIPT_APPROVE` и на отображение состояния/метки. В UI нет видимой метки
`Dangerous Script`: свойство `RequiresDirect3D` объявлено, но ни один AXAML/код
представления его не читает. Утверждение плана о проверке headless TweakerUI
(`lua-directx-api.md:887-891`) в дереве не подтверждено.

**Последствия:** непроверенные ветки подтверждения могут оставлять скрипт
включённым/выключенным не так, как обещает план; пользователь не видит обещанного
признака опасного скрипта; регрессия UI-состояния не будет поймана тестами.

**Рекомендация:** добавить тесты на `GameScripts.ReconcileApprovals`, `ScriptsConfig`
(уже частично есть), ответы `ScriptWire` и поведение `ScriptsViewModel` (включая оба
режима и гонки); добавить снимок/стенд для диалога и метки; либо явно зафиксировать,
что метка не входит в эту фазу.

### Minor 6. `bg_work::poll()` теперь зависит от отрисовки overlay-кадра; в Skybox остался устаревший комментарий

**Где:** `TweakerPlugin/src/ui/ui_main.cxx:194-196`;
`TweakerPlugin/src/skybox/skybox.cxx:833-835`;
`TweakerPlugin/src/framework/d3d9_hooks.cxx:413-451`;
`TweakerPlugin/src/lua/lua_shader.cxx:91-101,139-153`

**Что:** вызов `bg_work::poll()` перенесён из `skybox::poll_reload()` в начало
`ui::draw_frame()`. Сам `draw_frame` вызывается через `draw_overlay_frame()` только при
`device == g_bound_device`, заданном `g_ui_draw` и `TestCooperativeLevel() == D3D_OK`;
иначе ранний возврат. В `skybox.cxx:833-835` после удаления вызова остался комментарий
«Destroys the futures…» без кода. Завершение активных задач от этого не страдает:
результат `ShaderJob` забирается через `job:poll()`/`take()` из Lua-колбэка. Но
ретирование `future` при `cancel()`/`drop_owner()` (`lua_shader.cxx:91-101`,
`lua_shader.cxx:35-44`) происходит только в `bg_work::poll()`, поэтому при
потерянном/некооперативном устройстве или не отрисовываемом overlay накопление
`g_retired` и `pending()` не ограничено до shutdown.

**Последствия:** утечка отменённых future и завышенный `pending()` на время отсутствия
overlay-кадра; зависимость инфраструктурного слоя от UI-отрисовки; в плане заявлена
«общая граница кадра», фактически это граница отрисовки оверлея.

**Рекомендация:** перенести `bg_work::poll()` на общую границу кадра движка
(`engine_control` post/Present-путь, до проверки `TestCooperativeLevel`), либо
вызывать его из отдельного кадрового callback; удалить оставшийся комментарий в
`skybox.cxx`.

### Minor 7. Нарушения правил PCH/слоёв и зависимость `lua_config` от `ui/wire_text`

**Где:** `TweakerPlugin/src/lua/lua_config.cxx:8,10`;
`TweakerPlugin/src/lua/lua_script.cxx:7-9`;
`TweakerPlugin/src/lua/lua_d3d.cxx:18`

**Что:** `lua_config.cxx` включает `ui/wire_text.hxx` (направление lua → ui; ранее
такая зависимость была только у `lua_remote.cxx`, теперь она расширена на модуль
конфигурации), а `<map>`, `<bitset>` и `<bcrypt.h>` добавлены прямо в `.cxx` в обход
PCH; `bcrypt.lib` подключается `#pragma comment(lib, ...)` в исходнике вместо
явной зависимости CMake. `lua_config` также получил зависимость на `lua_script.hxx`.

**Последствия:** нарушение правил `code-style.md` об PCH и include; дублирование
общего кодека между слоями; сложнее переиспользовать `lua_config`/`lua_script` в
harness без лишних заголовков; `bcrypt.lib`/новый Windows API не видны в списке
зависимостей цели.

**Рекомендация:** перенести общий percent-кодек из `ui/wire_text` в общий
`framework`/`plugin`-модуль (или явно закрепить его как общий), добавить
`<map>`/`<bitset>` в PCH (а `bcrypt.h` — в PCH и `bcrypt` — в
`target_link_libraries`), убрать `#pragma comment(lib)`.

### Nit 8. Изменение диагностики пустого шейдера в старом пути Skybox

**Где:** `TweakerPlugin/src/framework/hlsl.cxx:50-55`,
`TweakerPlugin/src/skybox/sky_compile.cxx:138-145`

**Что:** старый `sky_compile::shader` передавал пустой исходник в `D3DCompile` и получал
сообщение компилятора; новый общий `hlsl::compile` до вызова компилятора возвращает
«the source is empty». Это меняет наблюдаемое поведение существующей подсистемы
Skybox (и её возможные проверки диагностики) без отдельного теста/записи.

**Последствия:** потенциальное изменение текста ошибки/поведения Skybox при пустом
шейдере; при ревью старого пути это выглядит как неоговорённое изменение контракта.

**Рекомендация:** сохранить прежнее поведение либо явно покрыть его тестом и
задокументировать.

## Соответствие плана и реализации

Совпадает с планом:
- `@requires direct3d` в `twproject.json`/`twproject.schema.json`, запись `-- @requires`
  в `Linker`, проверка `ManifestReader`, `ApiChecker` с capability (`TW0308`);
- допуск по SHA-256 снимка файла, `approval.*` в `scripts.cfg`, отзыв при изменении
  файла/удалении, диалоги и `SCRIPT_APPROVE`/расширение `SCRIPT_STATE`;
- `tw.api_version = 9`, `tw.dx` только в фасаде окружения, отсутствие `ffi` у скрипта;
- `tw.dx.on_frame` через HUD-канал, `object3d_ch:on_draw` через `channel_shim` и
  `StateStack` поверх `d3d9::state_scope`;
- HLSL через общий `framework/hlsl` и `bg_work`, `ShaderJob` с `poll`/`cancel`,
  лимиты задач, отложенный `drop_owner`;
- перенос общего `bg_work::poll` из Skybox и обновление документации API/схемы.

Расхождения и недоделанные места:
- **проверяемость:** план утверждает, что LuaJIT harness прошёл (`lua-directx-api.md:693,1050,1077`),
  но harness в дереве не обновлён и не запускается (Blocker 1); генерация `api.json`
  не поддерживает `tw.dx`/`requires`/`param_types`;
- **UI:** обещанная метка `Dangerous Script` не выведена (Major 5);
- **шейдеры:** план §5.1 говорит о загрузке шейдера при первом применении, а
  `tw_dx_shader()` вызывает `shader::prepare()` сразу в Lua-вызове
  (`lua_d3d.cxx:771-787`); план требует фиксировать байты запроса при изменении
  storage, но для незакэшированного файла сохраняется только путь и worker читает
  его позже (`lua_shader.cxx:180,204-210,523-534`); формулировка о релизе ресурсов до
  Reset в §5.1 расходится с сохранением успешно созданных шейдеров после Reset
  (`lua_shader.cxx:110-117`, `lua_d3d.cxx:491-495`);
- **версии/документы:** §1 плана всё ещё говорит о `DevTools/Sources/3d_tweaks` с
  `api: 4` и HUD-шаблоне, тогда как §8.8 — про API 8 и Texture Filtering, а фактически
  API 9; публичные мануалы указывают 6/8 (Major 2);
- **совместимость ImportObject:** документация относит ImportObject к API 8
  (`api-reference.md:743`, `authoring.md:327`), но runtime-проверка в
  `lua_d3d.cxx:570-576` пускает его уже при API 7; согласовать контракт;
- **старый путь Skybox:** меняется диагностика пустого шейдера (Nit 8), а
  `bg_work::poll` перенесён не на общую границу кадра движка (Minor 6).
