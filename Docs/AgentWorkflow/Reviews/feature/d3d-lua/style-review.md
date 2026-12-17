# Ревью стиля и code smells: ветка `feature/d3d-lua`

## Резюме и общий вывод

Проверен рабочий diff относительно `23db471` (64 файла) и пять untracked-файлов
(`framework/hlsl.*`, `lua/lua_shader.*`, `lua/prelude/direct3d.lua`). Прочитаны
актуальные инструкции (`AGENTS.md`, `Docs/AgentWorkflow/*`, `code-style.md`,
`.clang-format`, `.clang-tidy`, архитектура, принципы, development) и план
`Docs/Internal/Plans/Features/LuaD3D/lua-directx-api.md`.

В целом C++-часть следует принятому стилю: новые файлы имеют CRLF, 4 пробела,
фигурные скобки у функций/namespace на новой строке, скобки у `if`/`for`/`while`
обязательны, имена в `snake_case`, хуки и file-local состояние сосредоточены в
anonymous namespace, публичные объявления вынесены в `.hxx`, детали — в `.cxx`.
Табы не используются, ширина строк проверена. Lua-prelude и C#-слой сохраняют
общие соглашения MVVM и существующих слоёв, новых AXAML-стилей нет.

Блокеров в рамках профиля «стиль и code smells» нет. К существенным замечаниям
относятся: системные заголовки и `#pragma comment(lib)` в обход PCH/CMake;
перегруженная приёмка скриптов в `lua_registry`; размазанное владение
DX-областью и двойное закрытие в объектном draw; устаревшие версии API в
публичных мануалах и сгенерированных definitions; прямое противоречие о
совместимости скриптов/скайбоксов в нормативных документах. Остальное —
локальные отклонения форматирования, несогласованность комментариев и
дублирование политики между native/C#.

Сборка и тесты в рамках этого ревью не запускались; проверялись исходники,
рабочий diff, окончания строк, ширина строк и документация.

## Major

### M1. [C++] Системные заголовки и линковка добавлены в обход PCH и CMake

**Где:** `TweakerPlugin/src/lua/lua_config.cxx:10` (`#include <map>`),
`TweakerPlugin/src/lua/lua_d3d.cxx:18` (`#include <bitset>`),
`TweakerPlugin/src/lua/lua_script.cxx:7` (`#include <bcrypt.h>`),
`TweakerPlugin/src/lua/lua_script.cxx:9` (`#pragma comment(lib, "bcrypt.lib")`).

Правило `code-style.md` («PCH, include и forward declarations») требует сначала
проверить `TweakerPlugin/src/pch.hxx` и при отсутствии заголовка добавить его
туда, а не в отдельный `.cxx`. Сам PCH прямо заявляет: «every third-party / SDK
include used anywhere in this project lives here, and only here`. `#pragma
comment(lib, ...)` в проектном коде также не встречается больше нигде: линковка
задаётся CMake, а не исходником.

**Рекомендация:** перенести `<map>`, `<bitset>` и `<bcrypt.h>` в `pch.hxx` (или
явно обосновать локальное исключение в PCH), а `bcrypt.lib` подключить через
`target_link_libraries` в CMake и удалить `#pragma comment`.

### M2. [C++] `lua_registry::admit`/`revoke`: длинная процедура с побочными эффектами

**Где:** `TweakerPlugin/src/lua/lua_registry.cxx:154-171` (`revoke`),
`TweakerPlugin/src/lua/lua_registry.cxx:174-240` (`admit`),
`TweakerPlugin/src/lua/lua_registry.cxx:242-249` (`start_if_enabled`).

`admit` занимает 67 строк и смешивает чтение файла, разбор заголовка, подсчёт
SHA-256, проверку требований/API, отзыв допуска и мутацию полей `script`.
Например, в условии стоит побочный эффект:
`if(!tw::lua::read_source(script.path, source.emplace()))` (:178). Ветки отказа
читаются тяжело: возврат `true` при неудачном чтении обычного скрипта
(:180-182) и условие
`if(script.admission_message.empty() || config::enabled(script.file))` (:229)
требуют комментария, которого рядом нет. `revoke` к тому же пишет в
`admission_message` служебный текст для лога и только при определённом условии
вызывает `log::event` (:162-169). В `rescan` результат `admit` сознательно
отбрасывается: `(void)admit(entry, source);` (:421), что также не объяснено.

**Рекомендация:** разбить `admit` на небольшие функции с явными именами
(например, `read_snapshot`, `check_capability`, `check_approval`,
`apply_revocation`) и возвращать типизированный результат/причину вместо
нескольких флагов и мутаций. Чтение файла сделать отдельным шагом без
`source.emplace()` внутри условия. Для веток «обычный скрипт без допуска» и
«старое сообщение уже задано» добавить комментарии и покрыть их тестами.
Результат `admit` в `rescan` либо использовать, либо явно прокомментировать,
почему он игнорируется.

### M3. [C++/Lua] Владение DX-областью размазано, объектный draw закрывает её дважды

**Где:** `TweakerPlugin/src/lua/lua_d3d.cxx:265-266` (после
`dispatch_dx_draw` безусловно вызывается `tw_dx_end()`),
`TweakerPlugin/src/lua/lua_d3d.cxx:716-724` (`tw_dx_finish_draw` уже вызывает
`tw_dx_end()`), `TweakerPlugin/src/lua/prelude/callbacks.lua:335-336`
(вызывается `C.tw_dx_finish_draw`), `TweakerPlugin/src/lua/prelude/callbacks.lua:326-327`
(для frame-пути закрытие сделано отдельно),
`TweakerPlugin/src/lua/prelude/direct3d.lua:274-281` (`S.call_dx` открывает
токен через `tw_dx_begin()`).

Токен открывается в `S.call_dx`, а закрывается в разных местах: в Lua после
`guarded` для frame-пути, в `tw_dx_finish_draw` для draw-пути и дополнительно
в C++-цикле `draw_geometry`. В объектном draw получается двойное закрытие одной
области. Вызовы `tw_dx_end()` идемпотентны, поэтому это работает, но контракт
«кто открыл — тот закрыл» нарушен, и в горячем пути легко оставить область
открытой или закрыть чужую.

**Рекомендация:** сделать владельцем области один слой. Например, пусть
`S.call_dx`/обёртка диспетчера используют RAII-scope, который закрывает токен
после любого исхода, а `finish_draw` лишь сообщает native-стороне, какие
изменения принять до закрытия. Убрать дублирующий `tw_dx_end()` в
`draw_geometry` или в `tw_dx_finish_draw` и описать контракт в комментарии у
`S.call_dx`.

### M4. [Docs] Публичные мануалы и сгенерированные definitions указывают неверные версии API

**Где:** `Docs/scripting/api-reference.md:1000` — «The current version is `6`»;
`Docs/scripting/authoring.md:132` — «`twllink --new` writes the current
version, `8`»; `Docs/scripting/tw.def.lua:725` — сгенерированный текст также
говорит «current version is `6`». Фактическое значение —
`TweakerPlugin/src/lua/prelude/core.lua:81` (`tw.api_version = 9`),
`Docs/scripting/api.json:4` (`"api": 9`), а `--new` берёт
`ApiDescription.Embedded.Api` (`TweakerLuaLinker/Cli.cs:158`), то есть 9.

Кроме того, абзац `api-reference.md:1000-1003` перечисляет только API 4/5/6,
хотя в том же документе описаны API 7, 8 и 9; пример в
`authoring.md:303` всё ещё показывает `-- @api 4` в общем описании заголовка.
`tw.def.lua` — генерируемый файл; ручная правка не заменяет исправление
источника.

**Рекомендация:** исправить `api-reference.md` (текущая версия 9, перечислить
7–9) и `authoring.md` (current version 9), затем перегенерировать
`tw.def.lua` штатной командой `TWLLINK_UPDATE_DEFS=1` и убедиться, что
генерация даёт только ожидаемый diff.

### M5. [Docs] Нормативный документ противоречит `AGENTS.md` о выпущенности скриптов

**Где:** `Docs/AgentWorkflow/project-principles.md:11-13` —
«**Скрипты и скайбоксы выпущены:** breaking changes API и форматов в этих
областях требуют обратной совместимости…»; `AGENTS.md:61-62` —
«Скрипты и скайбоксы не выпущены: их breaking changes не требуют обратной
совместимости».

`Docs/AgentWorkflow/README.md:19-22` требует при неразрешённом противоречии
фиксировать обе ссылки и вопрос владельцу, не выбирая версию только по дате.
Сейчас в одном рабочем дереве два противоположных правила верхнего уровня.

**Рекомендация:** синхронизировать формулировки в одном изменении (если решение
владельца — «выпущены», обновить и `AGENTS.md`, и связанные ссылки; иначе
вернуть прежнее утверждение в `project-principles.md` либо явно оформить
переходный статус с вопросом владельцу).

### M6. [Lua/Generated] `api.json` содержит поля, которые текущий генератор не умеет создавать

**Где:** `Docs/scripting/api.json:119-120, 149-150, 289, 303-304`
(`param_types`, `requires`), `TweakerPlugin/src/lua/prelude/direct3d.lua:289-297`
(`S.api_param_types`), `TweakerPlugin/harness/lua/ljtest.cxx:1770-1922`
(генератор `k_api_describe`).

В `api.json` записаны `requires` у `tw.dx` и `param_types` у новых функций, но
генератор в текущем рабочем дереве `ljtest.cxx` не читает
`S.api_param_types` и не выводит ни `requires`, ни `param_types` (в
`entry()`/`describe()` этих полей нет; сам `S.api_param_types` в harness не
упоминается). Значит, повторная генерация `TW_API_UPDATE=1` не воспроизведёт
закоммиченный файл, а `check_api_description` может его отвергнуть; metadata в
prelude при этом никем в дереве не используется. Это нарушает правило
development.md: генерация и источник обновляются вместе.

**Рекомендация:** включить в это изменение соответствующую правку harness
(чтение `S.api_param_types` и `requires`, их запись в JSON) и обновить
подмодуль/приложить её в ревью; либо убрать ручные поля и metadata-таблицу,
перегенерировать `api.json` штатно и тогда уже учить генератор. Проверить
`ljtest` без `TW_API_UPDATE` как обычную проверку.

## Minor

### m1. [C++] Группы include не разделены по корневому пути

**Где:** `TweakerPlugin/src/framework/hlsl.cxx:3-4` (`framework/…` и
`plugin/…` вплотную), `TweakerPlugin/src/lua/lua_shader.cxx:5-10`
(`framework/…`, `lua/…`, `plugin/…` без пустых строк),
`TweakerPlugin/src/lua/lua_config.cxx:6-8` (`plugin/…` и `ui/…` вплотную),
`TweakerPlugin/src/skybox/sky_compile.cxx:5-7` (`framework/…` и `plugin/…`).

Правило `code-style.md` («PCH, include и forward declarations») требует группы
по корневому пути и пустую строку между группами, например
`framework/foo.hxx` → пустая строка → `plugin/bar.hxx`.

**Рекомендация:** расставить пустые строки между группами; сортировку внутри
группы сохранить.

### m2. [C++] Две новые строки превышают лимит 140 символов

**Где:** `TweakerPlugin/src/framework/d3d9_hooks.cxx:627` (143 символа,
`return o_draw_indexed_primitive(...)`),
`TweakerPlugin/src/lua/api/api_hooks.cxx:214` (144 символа, `failed_target`).

**Рекомендация:** перенести аргументы/операторы по правилам `BinPackArguments:
false` и ширины 140; это простые механические правки.

### m3. [C++] Однострочные лямбды в новом коде

**Где:** `TweakerPlugin/src/lua/lua_d3d.cxx:87, 116, 119, 234, 603`;
`TweakerPlugin/src/lua/lua_config.cxx:118`.

Пример: `other.visit([&](UINT first, auto data) { set(first, data); });`
(`lua_d3d.cxx:87`). В `TweakerPlugin/.clang-format` задано
`AllowShortLambdasOnASingleLine: false`; локальный стиль соседних модулей также
обычно разворачивает тело лямбды. В дереве уже есть подобные однострочные
лямбды (`lua_sched.cxx`, `api_hooks.cxx`), но новый код не должен добавлять их
дальше.

**Рекомендация:** развернуть тело каждой новой лямбды в фигурные скобки на
отдельных строках, чтобы форматирование не зависело от ручной проверки.

### m4. [C++] Имена хука и указателя оригинала не соответствуют соглашению

**Где:** `TweakerPlugin/src/lua/lua_d3d.cxx:290` — `hook_stream`;
`TweakerPlugin/src/lua/lua_d3d.cxx:203` — `g_stream`.

`code-style.md` («Именование C++») требует для хука `hk_*` или `*_hook`, а для
указателя на оригинал — `o_*` или `true_*`. Новый хук напрямую перехватывает
`StreamVertexData` через Detours, но назван `hook_stream`, а оригинал —
`g_stream`, что к тому же конфликтует по смыслу с локальной переменной
`stream` (вершинный stream) в `draw_up` (`lua_d3d.cxx:351`).

**Рекомендация:** переименовать в `hk_stream` (или `stream_hook`) и `o_stream`.

### m5. [C++] Новый enum без `enum class` и C API не в своих заголовках

**Где:** `TweakerPlugin/src/lua/lua_script.hxx:53` —
`enum script_requirement : unsigned`; `TweakerPlugin/src/lua/lua_d3d.hxx:17-33`
и `TweakerPlugin/src/lua/lua_shader.hxx:18-25` — объявления `tw_dx_*` в
`tw::lua::api`; `TweakerPlugin/src/lua/prelude/abi.lua:24` — комментарий
«Signatures must match the declarations in src/lua/api/*.hxx».

Соседние перечисления в проекте — `enum class callback`, `enum class
script_state`; новый bitmask-enum сделан обычным `enum`. Объявления C API
традиционно лежат в `src/lua/api/api_*.hxx`, но новые `tw_dx_*` распределены по
`lua_d3d.hxx`/`lua_shader.hxx`, из-за чего комментарий в `abi.lua` стал
неверным. Дополнительно в `lua_shader.hxx:21` параметр объявлен как `profile`,
а в `lua_shader.cxx:159` — как `target`; имена параметров в объявлении и
определении должны совпадать.

**Рекомендация:** сделать enum `enum class` (при необходимости с операторами
для маски), перенести C-объявления в `lua/api/api_d3d.hxx` и
`lua/api/api_shader.hxx` либо явно закрепить новый порядок и обновить
комментарий в `abi.lua`; выровнять имена параметров.

### m6. [C++] Магические коды и неявная связь enum с массивом в шейдерном API

**Где:** `TweakerPlugin/src/lua/lua_shader.cxx:22` (`status { pending, ready,
failed }`), `:226` (`return 3;` для отсутствующей/отменённой задачи),
`:159-216` (коды `-1..-4` из `tw_dx_compile_shader`),
`TweakerPlugin/src/lua/prelude/direct3d.lua:75-82` (таблица
`submission_errors` и `job_states` с теми же числами),
`TweakerPlugin/src/framework/hlsl.hxx:5` и
`TweakerPlugin/src/framework/hlsl.cxx:57` (`profile` и массив строк),
`TweakerPlugin/src/lua/lua_d3d.cxx:164-165` (проверка диапазона
`target > profile::pixel_2`).

Коды возврата C API и статусы дублируются в двух языках без именованных
констант; `cancelled` в native-перечислении отсутствует и подменяется
литералом `3`. Профиль компилятора индексирует массив по порядку `enum`, а
проверка диапазона опирается на последний элемент — при перестановке элементов
ошибка будет молчаливой.

**Рекомендация:** завести именованные константы/enum для кодов ошибок и
статусов (включая `cancelled`), синхронизировать их с prelude комментарием;
для профиля использовать `std::array` с индексацией по `enum` и
`static_assert` на размер либо функцию `profile_name()`, а не порядок значений.

### m7. [C++] Неиспользуемые structured bindings в циклах по задачам

**Где:** `TweakerPlugin/src/lua/lua_shader.cxx:105` и `:112` —
`for(auto& [id, entry] : g_jobs)`; переменная `id` не используется.

**Рекомендация:** использовать `for(auto& pair : g_jobs) { auto& entry =
*pair.second; … }` или `std::views::values`, чтобы не провоцировать
предупреждения и не вводить мнимую значимость ключа.

### m8. [C++] Разбор и сохранение `scripts.cfg`: скрытые правила и потеря комментариев

**Где:** `TweakerPlugin/src/lua/lua_config.cxx:88` (условный `rfind('=')` только
для `script.`, без комментария), `:121-124` (дубликат `approval.` молча
обнуляется), `:162-185` (сохранение переписывает заголовок и выводит
`g_engine_lines` сырыми строками), `:242` (`save()` в `revoke_absent`
игнорируется), `TweakerPlugin/src/lua/lua_registry.cxx:317`
(`config::save()` в `apply` игнорируется).

`rfind` нужен, потому что имя скрипта может содержать `=`; в C#-парсере
аналогичное решение (`ScriptsConfig.cs:227`) тоже не прокомментировано.
Дубликат approval-записи трактуется как повреждённая запись — это неочевидно и
не описано рядом. Старый `save()` писал поясняющие комментарии к
`engine.settle_*`; теперь они не воспроизводятся, а `g_engine_lines` может
содержать произвольные строки `engine.*` без объяснения.

**Рекомендация:** добавить комментарии к неочевидным правилам разбора и
дубликатам, проверить/закрепить тестом сохранение комментариев и
неизвестных `engine.*` строк; результат `save()` либо обрабатывать, либо
явно документировать, почему ошибка записи здесь не меняет решение.

### m9. [C++] `lua_storage`: дублирование правила пути и неполный контракт нового API

**Где:** `TweakerPlugin/src/lua/lua_storage.cxx:516` —
`g_root / entry->path.stem()`; то же правило сформировано в
`lua_storage.cxx:188` (`slot->dir = g_root / script->path.stem();`).
`TweakerPlugin/src/lua/lua_storage.hxx:46-52` — новые `read_request`,
`snapshot_read`, `read_snapshot` описаны одной строкой.

Путь папки скрипта вычисляется в двух местах; изменение правила именования
папок (описанного в шапке `lua_storage.hxx`) приведёт к расхождению.
Контракт `read_request` (когда `path` заполняется, когда `bytes`, и кто читает
файл позже) в заголовке не раскрыт.

**Рекомендация:** вынести функцию `script_dir(owner)`/`script_dir(const
script&)` и использовать её в `touch` и `snapshot_read`; дополнить описание
структуры и функций в заголовке.

### m10. [C++] UI-диалог допуска: магическая ширина и дублирование текста

**Где:** `TweakerPlugin/src/lua/lua_ui.cxx:572-603` — новый модальный диалог;
`:584` — `420.f`; `:585-586` — текст;
`TweakerUI/ViewModels/ScriptsViewModel.cs:576-578` — тот же сценарий на стороне
TweakerUI.

Диалог использует сырой `ImGui::BeginPopupModal`/`ImGui::Button` без
соседних комментариев, тогда как в `lua_ui.cxx` для размеров и отступов обычно
используются именованные константы (`k_button_w`, `k_control_h`, `k_gap`).
Пользовательский текст и заголовок продублированы в C# и Lua в немного разных
формулировках («This script…» против «{file}…»), что усложняет поддержку
переводов и согласованность.

**Рекомендация:** вынести ширину в именованную константу (или использовать
общий helper), а строки диалога держать в одном согласованном виде; по
возможности переиспользовать существующий UI-кит вместо новой копии
построения модального окна.

### m11. [C#] Нет XML-документации у новых публичных членов

**Где:** `TweakerCore/Scripting/ScriptHeader.cs:9-27` (`ScriptRequirements`,
`ScriptSnapshot`, `Problem`, `IsSha256`), `:49-51`
(`Requirements`/`Dangerous`/`RequirementError`),
`TweakerCore/Scripting/GameScripts.cs:36-37`, `:152`,
`TweakerCore/Scripting/ScriptsConfig.cs:73-100`,
`TweakerUI/Core/ScriptsOverlayBridge.cs:59`,
`TweakerUI/Models/ScriptRowViewModel.cs:145`.

В этих файлах почти каждый существующий публичный тип и член имеет
`<summary>` с описанием контракта и обоснованием; новые публичные элементы
оставлены без комментариев.

**Рекомендация:** добавить `<summary>` в том же стиле, особенно для
`ScriptSnapshot.Problem`, `ScriptRequirements`, `NeedsRevocation` и
`ConnectionRevision` (единицы/смысл ревизии).

### m12. [C#] Дублирование политики допуска и сложные выражения сообщений

**Где:** `TweakerCore/Scripting/ScriptHeader.cs:18, 20-23` — текст
`@requires direct3d needs @api 5 or higher` и константа
`Direct3DAdmissionApi = 5`; `TweakerCore/Scripting/GameScripts.cs:121-123` —
вложенный тернарный оператор `AdmissionMessage`; те же формулировки повторены
в `TweakerPlugin/src/lua/lua_registry.cxx:185, 217, 223, 230` и
`TweakerUI/ViewModels/ScriptsViewModel.cs:605-606`; порог `5` и строка
`"direct3d"` повторены в `TweakerLuaLinker/Project/ManifestReader.cs:109-111`
и `lua_script.cxx`/`lua_script.hxx`.

Сообщения должны совпадать для offline/live, но ни один из слоёв не ссылается
на общий источник; при изменении текста или минимальной версии API легко
разъехаться. Вложенный тернарный оператор в `GameScripts.cs:121-123` трудно
читать.

**Рекомендация:** выделить константы capability/минимальной версии и, если
возможно, общий набор сообщений (или хотя бы зафиксировать их тестами
соответствия offline/live); заменить тернарный оператор на явные `if` с
локальными переменными.

### m13. [C#] Изменение разбора `=` и логика отзыва допуска без пояснений

**Где:** `TweakerCore/Scripting/ScriptsConfig.cs:227` — `LastIndexOf('=')`
вместо прежнего `IndexOf`, при том что native-парсер применяет `rfind` только к
`script.`-строкам (`TweakerPlugin/src/lua/lua_config.cxx:88`);
`ScriptsConfig.cs:92-100` — `NeedsRevocation` одной длинной формулой;
`ScriptsConfig.cs:118-144` — `SetEnabled` смешивает снятие approval-строк,
добавление заголовка и постановку `script.*=0`.

Поведение в итоге совместимо для `script.`-строк, но причина изменения
`IndexOf` → `LastIndexOf` и отличие от native-ветвления не зафиксированы;
`NeedsRevocation` читается как несколько перекрывающихся условий без имён.

**Рекомендация:** добавить комментарий и тест на имя с `=`, при желании
привести условие разбора к тому же виду, что и native; разбить
`NeedsRevocation` на именованные булевы части и описать каждый случай в
`<summary>`.

### m14. [C#] `ConfirmApprovalAsync`: длинный метод и молчаливое отбрасывание повторов

**Где:** `TweakerUI/ViewModels/ScriptsViewModel.cs:567-628`;
`:569-570` — при повторном вызове метод сразу выходит, хотя вызывающий код
при этом уже показал/сбросил переключатель.

Метод на 62 строки объединяет диалог, проверку ревизии соединения, live-offline
ветки, повторное чтение файла, запись конфига и уведомления. Флаг
`_confirmingApproval` предотвращает наложение диалогов, но второй клик
пользователя не получает никакого отклика, что выглядит как «кнопка не
сработала».

**Рекомендация:** вынести проверку/сохранение в отдельные небольшие методы
(как это уже сделано для restore/refresh), а при занятом диалоге либо
показывать информацию, либо явно блокировать действие в UI/команде, чтобы
поведение было предсказуемым.

### m15. [Docs] План и комментарии отстали от переноса `bg_work::poll()`

**Где:** `Docs/Internal/Plans/Features/LuaD3D/lua-directx-api.md:455` —
«Текущий `bg_work::poll()` вызывается из `skybox::poll_reload`»;
`:462` — ссылка на `TweakerPlugin/src/skybox/skybox.cxx`;
`TweakerPlugin/src/skybox/skybox.cxx:833-834` — оставшийся без вызова
комментарий «Destroys the futures of compiles…»; фактический вызов теперь
`TweakerPlugin/src/ui/ui_main.cxx:196`.

Комментарий в `skybox.cxx` остался после удаления строки `poll()` и теперь
вводит в заблуждение; план ссылается на старую точку. Дополнительно в плане
есть расхождения: `:30` — `api: 4`, тогда как §8.8 (`:1097`) говорит про
`@api 8`; статус `:3` датирован 15 декабря, а `:700` уже содержит игровой
прогон 16 декабря; описание диалога `:26-28` дано по-русски, а UI показывает
английский текст (`lua_ui.cxx:572-595`).

**Рекомендация:** перенести комментарий о `poll()` к новой общей точке
кадра или удалить его; обновить план (§5.1, ссылку, версию проекта, дату
статуса и описание языка диалога), чтобы документ соответствовал реализации.

### m16. [Docs] Неверный термин «group index» в описании `object3d_ch`

**Где:** `Docs/scripting/api-reference.md:741` — «by group and channel name
or zero-based group index»; тот же текст сгенерирован в
`Docs/scripting/tw.def.lua:1017`.

Второй параметр `name_or_index` — это имя или индекс **канала внутри группы**
(см. план `lua-directx-api.md:283-285` и `api.json`: `name_or_index`), а не
индекс группы. Документация вводит автора в заблуждение при выборе индекса.

**Рекомендация:** заменить на «zero-based channel index» (в источнике
`api-reference.md`), затем перегенерировать `tw.def.lua`.

### m17. [Docs] Обобщение про «отрицательный HRESULT после окончания области» противоречит `max_anisotropy`

**Где:** `Docs/scripting/api-reference.md:878-879` — «Its methods return a
negative HRESULT when called after that scope has ended»;
`api-reference.md:814-816` — `state:max_anisotropy()` возвращает `0`, если
StateStack истёк (реализация:
`TweakerPlugin/src/lua/lua_d3d.cxx:763-768`).

**Рекомендация:** уточнить, что отрицательный HRESULT возвращают методы с
HRESULT-возвратом, а `max_anisotropy` в этом случае возвращает `0`;
синхронизировать описание в `tw.def.lua` генерацией.

## Nit

### n1. [Lua] Версии API зашиты в текст ошибок

`TweakerPlugin/src/lua/prelude/direct3d.lua:78` («with API 9»), `:208` и `:216`
(«API 7»). При следующем повышении `tw.api_version` эти строки устареют.
**Рекомендация:** использовать именованные константы версии или не указывать
номер в тексте ошибки.

### n2. [Lua] `submit` использует `false` и `0` как разные признаки неудачи

`TweakerPlugin/src/lua/prelude/direct3d.lua:107-110`:
`local profile = type(options) == "table" and profiles[options.profile]` и затем
`profile == nil or profile == false`. Нулевой профиль `ps_3_0` — допустимое
значение (`0` truthy в Lua), поэтому проверка смешивает отсутствие таблицы с
отсутствующей записью.
**Рекомендация:** явно проверить `type(options) == "table"` и затем
`profiles[options.profile]`, не используя ложные булевы значения как признак
ошибки.

### n3. [Tests] Имя теста обещает больше, чем проверяет

`TweakerCore.Tests/Scripting/ScriptHeaderTests.cs:104` —
`AnUnrecognizedRequirementBlocksAnOtherwiseRecognizedCapability`. Тест
проверяет только, что заголовок сохраняет распознанную возможность и
заполняет `RequirementError`; блокировка запуска происходит на другом слое
(`admit`/admission).
**Рекомендация:** переименовать вроде
`AnUnrecognizedRequirementIsReportedAlongsideARecognizedCapability`, чтобы имя
соответствовало проверяемому поведению.

