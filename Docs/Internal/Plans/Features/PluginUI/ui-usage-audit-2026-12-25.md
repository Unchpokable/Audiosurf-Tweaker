# Аудит использования UI-фреймворка TweakerPlugin — 25.12.2026

**Статус:** только аудит, продуктовый код не менялся. HEAD `9e9f63a` (ветка `feature/plugin-ui`,
рабочее дерево на начало аудита чистое). Сравнение велось с состоянием после прошлого аудита
(`806a773`), с учётом merge `origin/Revive` (`9e9f63a`).

## 1. Что изменилось с прошлого аудита

- **`8eab336`** — наш backdrop/glass (Ф0–Ф1): `ui/backdrop.*`, `framework/overlay_glass.*`,
  `d3d9_state` scissor/viewport, `smoke/gl_backdrop.*`, glass-сцены, `effects=on|off`.
- **`c0c6ab8`, `23fb15b`, `7660c41`, `a54b28c` и merge `9e9f63a`** — большие обновления Direct3D/Lua
  (геометрия, render targets, API 11, профилировщик). В UI-слое **новый потребитель один**:
  `TweakerPlugin/src/lua/lua_profiler_ui.cxx` (482 строки, новый файл), встроенный в существующую
  вкладку **Scripts** как подэкран «Profiler».
- **`lua_ui.cxx`** дополнен: кнопки `Profiler`/`Back to Scripts` (`:70-71`, `:654-680`), флаг
  `g_show_profiler` (`:50`), подсказка у Rescan (`:672-674`); `on_draw_ms` теперь суммирует
  `dx_draw + dx_geometry + dx_postprocess` (`:245-250`).
- **`ui/`-фреймворк (theme/kit/widgets/form/plugins) после `8eab336` не менялся.** Новых виджетов,
  рецептов или мест создания окон нет. `lua_profiler_ui.cxx` использует существующие
  `button`, `slider`, `list_view`, `popup_menu`, `kit::interact`, `kit::paint` и `theme`.
- `lua_performance-profiler.md:479-489` прямо фиксирует исключение: таблицы метрик используют
  ImGui для раскладки столбцов, а график/строки — `kit`. Там же сказано, что обновлённый интерфейс
  ещё ожидает игровой проверки.
- Новый попап `g_d3d_popup` (`lua_profiler_ui.cxx:77`) — ещё один потребитель `popup_menu`;
  на него автоматически распространяются наш topmost-fix, orphan-closing и glass-backdrop.

## 2. Актуальная карта потребителей UI-фреймворка

| Потребитель | Что использует | Изменение |
|---|---|---|
| `ui/plugins/interactive/menu.cxx` | `window_begin`/backdrop, `tab_view`, `button`, `toggle`, `segmented`, `item_group`, `color_field`, `list_view`, `paint`, `anim` | без изменений после `8eab336` |
| `ui/plugins/interactive/player.cxx` | `list_view`, `button`, `segmented`, `popup_menu`, `number_input`, `color_field`, `paint`, `anim` | без изменений |
| `skybox/sky_ui.cxx`, `sky_panel.cxx` | `button`, `toggle`, `segmented`, `slider`, `color_field`, `list_view`, `tab_view`, `window_begin`/backdrop, `paint`, `anim` | без изменений |
| `lua/lua_ui.cxx` | строки Scripts на `kit`, `toggle`, `button`, `theme`/`anim`, stock approval modal | **+ Profiler/Back buttons, подсказка Rescan** |
| **`lua/lua_profiler_ui.cxx`** (новый) | `button`, `slider`, `list_view`, `popup_menu`, `kit::interact`, `paint` (`row_background`, `label_row`, `paragraph`, `add_text_ellipsis`, `fit_text`, `to_u32`), `theme` | **новый потребитель**; ещё ~40 raw ImGui-вызовов |
| `lua/lua_tabs.cxx`, `ui/form` | `form` → виджеты | без изменений |
| `lua/api/api_hud.cxx` | `paint` (glow, polyline, text), `theme`, background draw list | без изменений |
| `smoke/*` | `tweaker_ui` widgets/kit/theme + backdrop | + glass-сцены; **Profiler UI не покрыт** |
| `framework/imgui_backend.cxx` | `theme`, backend, `overlay_glass` lifecycle | + glass |

## 3. Сырой ImGui в текущем дереве

### 3.1 Новое с прошлого аудита

- **`lua_profiler_ui.cxx`** — 70 вхождений `ImGui::`; из них пользовательских:
  - **Таблицы:** `begin_metrics` (`:203-252`) и D3D-детали (`:362-402`) — единственные
    `ImGui::BeginTable`/`Table*` во всём дереве. Заголовок рисуется вручную
    (`TableSetupColumn` + `TableNextRow` + `TableSetBgColor(..., paint::to_u32(theme::surface_soft))`),
    не через `TableHeadersRow`. Это намеренное исключение из profiler-плана, но не из
    `tweaker-plugin-widgets.md`.
  - **Тултипы:** `BeginTooltip/Text/EndTooltip` в графике (`:154-160`), `SetTooltip` у строки
    скрипта (`:272`), у выбора D3D (`:345`), у длительности истории (`:446`).
  - **Текст/раскладка:** `Text`, `TextColored`, `TextDisabled`, `TextUnformatted`, `SameLine`,
    `Spacing`, `AlignTextToFramePadding`, `IsItemHovered`, `CalcTextSize`, `PushID`/`PopID`,
    `GetCursorScreenPos`/`GetContentRegionAvail` (см. `:180-201`, `:254-285`, `:290-305`,
    `:365-401`, `:431-475`).
  - **График** (`:101-166`) и **строки скриптов** (`:254-285`) — `kit::interact` + собственный
    draw list; это нормальный паттерн для составной визуализации, не сырой контрол.
  - **Новых raw-окон/детей/popup-контролов нет:** `g_d3d_popup` — `popup_menu`, `g_d3d_list` —
    `list_view`, `g_frame_slider` — `slider`, `g_record`/`g_slowest`/`g_peak_lua` — `button`.
- **`lua_ui.cxx`**: добавлен `ImGui::IsItemHovered()` *после* `g_rescan_button.update()` и
  `SetTooltip` (`:672-674`). Это второй источник hover-состояния рядом с `button::hovered()`;
  безопаснее `if(g_rescan_button.hovered())`.
- Других добавленных `ImGui::` в продуктовом коде после `806a773` нет (кроме внутренностей
  `popup_menu`/`paint`/`overlay_glass`, относящихся к нашему backdrop).

### 3.2 Старые места, которые остаются

| Категория | Где сейчас | Комментарий |
|---|---|---|
| Approval modal | `lua_ui.cxx::draw_approval()` → `ui/widgets/confirm_dialog.*` | **исправлено 25.12:** сырой `BeginPopupModal`/`ImGui::Button` заменён общим `confirm_dialog`; см. §14 |
| Тултипы | всего **15** сайтов: `lua_profiler_ui` (4), `lua_ui` (7), `form` (1), `player` (2), `color_picker` (1) | было 10, новые +5; единого `paint::tooltip` нет |
| Стоковые поля/контролы | `number_input.cxx:82` (`InputScalar`), `slider.cxx:157-209` (`InputFloat`), `color_picker.cxx:412,431` (`InputScalar`/`InputText`), `sky_ui.cxx:213` (`TreeNode`), `form.cxx:610` (`Separator`) | без изменений; поля/пикер всё ещё не анимированы |
| Текст/раскладка | `lua_ui.cxx` (53), `sky_ui.cxx` (44), `lua_profiler_ui.cxx` (40), `player.cxx` (29), `menu.cxx` (21), `sky_panel.cxx` (2) | счётчики — по сырым control/text-вызовам вне `ui/widgets`/`kit`; Profiler добавил 40 |
| Свой draw list | `notefeed`, `pins`, `watermark`, `api_hud`, строки `player`/`lua_ui`, новый график Profiler | ожидаемо; `api_hud` — публичный контракт |

**Чего нет:** новых `ImGui::Begin`/`BeginChild`/`BeginPopup`/`ButtonBehavior`/`InvisibleButton` в
продуктовом коде вне уже известных мест. `tab_view` по-прежнему единственный владелец дочерних
окон вкладок; новый Profiler — не отдельная вкладка, а подэкран внутри страницы Scripts.

## 4. Что это значит для плана

1. **Profiler UI вне стенда.** `lua_profiler_ui.cxx` живёт в DLL и не линкуется в `smoke_test`;
   сцен Profiler в `scenes.cxx` нет. Любые правки его разметки/типографики/светлой темы сейчас
   проверяются только в игре. Нужно либо добавить минимальный mock-стенд/вынести view-часть в
   `tweaker_ui` (отдельное решение), либо явно включить Profiler в ручной чек-лист владельца.
2. **Таблицы — новый примитив.** Их нет в `kit`/`widgets`; `tweaker-plugin-widgets.md` не упоминает
   Profiler и это исключение. В дизайн-фазе (Ф4) таблицы/заголовки/строки нужно явно включить в
   типографику, light-тему и контрастную матрицу; в идеале — общий рецепт заголовка/строки
   (`paint`) или отдельный widget, а не ручной `TableSetBgColor` в потребителе. Если оставляем
   ImGui-таблицы как исключение — зафиксировать его в UI-гайде.
3. **Тултипы:** объём миграции на общий tooltip вырос с 10 до 15 сайтов, включая новый
   немедленный `BeginTooltip` в графике и три `SetTooltip` в Profiler. Это надо добавить в Ф3,
   иначе Profiler останется со старым поведением после редизайна.
4. **Motion/lifecycle:** переключение Profiler ↔ Scripts (`g_show_profiler`) — мгновенная смена
   содержимого внутри одной страницы, не `tab_view`; `tab_view` crossfade её не покрывает.
   **Решение владельца 25.12.2026:** Profiler переезжает во вложенный горизонтальный
   `tab_view` внутри Scripts (`Scripts | Profiler`); план — `ui-overhaul-plan.md` §13.
   Верхнее меню остаётся вертикальным; после переезда отдельный `presence` не нужен.
5. **API-совместимость:** новый потребитель закрепил использование методов
   `button` (`set_enabled`, `update`, `clicked`, `hovered`, `size`), `slider`, `list_view`,
   `popup_menu` (`open_at`, `opened`, `begin`, `close`, `end`) и kit-рецептов. Их сигнатуры
   входят в фактический C++-контракт наравне с прежними четырьмя TU; при рефакторинге фасадов
   учитывать Profiler.
6. **Попапы:** `g_d3d_popup` автоматически попадает под наш orphan-fix и topmost-удержание.
   `Back to Scripts`/начало записи при открытом popup — хороший новый сценарий ручной проверки
   (`close()` при клике вне; orphan при уходе с Profiler).
7. **Мелкие наблюдения:**
   - после `g_rescan_button.update()` новый `IsItemHovered()` лучше заменить на
     `g_rescan_button.hovered()` (единый источник ввода);
   - `g_show_profiler`, `g_selected_frame`, `g_selected_script` — файловые глобалы: закрытие и
     повторное открытие меню/вкладки сохраняет подэкран Profiler; это может быть намеренно, но
     стоит зафиксировать решение;
   - хинт «Scripts run top to bottom…» теперь идёт отдельной строкой после кнопок
     (`lua_ui.cxx:667-680`) вместо прежнего выравнивания по Rescan — проверить на снимке в игре;
   - `g_d3d_owner` при выгрузке выбранного скрипта остаётся старым id; UI показывает «Off»
     (`find()==nullptr`), но фактически выбор не сбрасывается — низкоприоритетная шероховатость
     данных, не фреймворка.

## 5. Предлагаемые правки плана (не сделаны)

- В карту потребителей UI-гайда добавить `lua_profiler_ui.cxx` и строку про его таблицы/тултипы.
- В Ф3: +5 тултипов, `g_rescan_button.hovered()`; Profiler ↔ Scripts после переезда на
  вложенный `tab_view` (см. §13 плана).
- В Ф4: таблицы/график/числовые строки Profiler в дизайн и light-тему; рецепт заголовка таблицы.
- В тестовый раздел: Profiler в ручной чек-лист и/или минимальный mock-стенд; добавить
  горизонтальные сцены `tab-view` (см. §13).
- В API-инварианты: перечислить методы, закреплённые новым потребителем.
- Профилировщик не требует изменений backdrop-архитектуры: его страница непрозрачна, а
  `g_d3d_popup` уже получает glass.

## 6. Проверка текущего состояния

- После перевода approval modal на `confirm_dialog` (`tweaker_ui_smoke.exe --shots
  Temp/ui-approval-new-full`): **54 сцены, 0 failed, 168 PNG**; 164 прежних снимка identical,
  4 новых кадра approval-сцены (`idle`, `hover-enable`, `confirmed`, `cancelled`).
- Сравнение с pre-merge `Temp/ui-final-shots`: 163 identical, 5 новых
  (`glass-popup-reopened-no-popup` + 4 кадра approval-сцены) — UI-снимки merge не изменил.
- В текущем `smoke/scenes.cxx` упоминаний Profiler нет (`--list` — 54 сцены, Profiler отсутствует);
  `approval-modal` и `approval-modal-cancel` — сцены нового `confirm_dialog`, см. §14.
- Продуктовый код не изменялся; изменены только документы: этот отчёт, §12
  `ui-overhaul-plan.md` и строка/примечание о Profiler в `tweaker-plugin-widgets.md`.
